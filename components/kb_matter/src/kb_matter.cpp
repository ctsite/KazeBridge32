// SPDX-License-Identifier: GPL-3.0-or-later
//
// The Matter bridge: an Aggregator with one bridged endpoint per unit,
// commissioned over the network only. Climate units are Thermostats,
// air purifiers are Air Purifiers, and ventilators and fans are Fans (all
// on and off only). Dehumidifiers have no Matter device type that controllers
// show yet, so they stay HomeKit and MQTT only.
//
// Endpoint IDs are kept in each unit's document, so a unit keeps its
// endpoint across restarts and updates. The passcode, discriminator and
// salt are made on first use and kept in the factory partition.

#include "kb_matter.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

#include <new>

#include <app/clusters/electrical-power-measurement-server/ElectricalPowerMeasurementDelegate.h>
#include <app/clusters/fan-control-server/CodegenIntegration.h>
#include <app/clusters/power-topology-server/PowerTopologyDelegate.h>
#include <app/reporting/reporting.h>
#include <app/server/Server.h>
#include <crypto/CHIPCryptoPAL.h>
#include <data_model_provider/clusters/electrical_energy_measurement/integration.h>
#include <data_model_provider/clusters/electrical_power_measurement/integration.h>
#include <data_model_provider/clusters/temperature_measurement/integration.h>
#include <esp_matter.h>
#include <esp_matter_providers.h>
#include <lib/support/Span.h>
#include <platform/CommissionableDataProvider.h>
#include <platform/ESP32/ConfigurationManagerImpl.h>
#include <platform/internal/GenericDeviceInstanceInfoProvider.h>
#include <setup_payload/OnboardingCodesUtil.h>
#include <system/SystemClock.h>

#include "esp_attr.h"
#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_random.h"
#include "freertos/FreeRTOS.h"
#include "freertos/queue.h"
#include "freertos/task.h"
#include "kb_core.h"
#include "kb_identity.h"
#include "kb_net.h"
#include "kb_settings.h"

using namespace esp_matter;
using namespace chip::app::Clusters;

static const char *TAG = "matter";

// esp-matter allocates its data model, several KB for each bridged unit,
// from internal RAM only or from PSRAM only, chosen at build time. One
// image serves boards with PSRAM and without, so the linker sends its
// allocations here (CMakeLists.txt): PSRAM first, internal RAM when there
// is no PSRAM or it is full. Internal RAM is what TLS, task stacks and the
// network run short of.
extern "C" IRAM_ATTR void *__wrap__Z21esp_matter_mem_callocjj(size_t n, size_t size)
{
    return heap_caps_calloc_prefer(n, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

extern "C" IRAM_ATTR void *__wrap__Z22esp_matter_mem_reallocPvj(void *ptr, size_t size)
{
    return heap_caps_realloc_prefer(ptr, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT,
                                    MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

// Every unit gets an endpoint, next to the root and the aggregator, which
// count among the dynamic endpoints too. The rest are for the parts the
// person turns on (an outdoor temperature sensor), so a part never takes a
// unit's endpoint.
static_assert(CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT >= CONFIG_KB_MAX_UNITS + 2,
              "Matter needs an endpoint per unit plus two: see tools/kb_config.py");
#define MT_PARTS_MAX (CONFIG_ESP_MATTER_MAX_DYNAMIC_ENDPOINT_COUNT - 2 - CONFIG_KB_MAX_UNITS)

// The longest a commissioning window may stay open on a commissioned
// device (Matter 5.4.2.3).
#define PAIRING_WINDOW_S (15 * 60)
// The kinds with a Matter device type that controllers show. Dehumidifiers
// have none, so they stay HomeKit and MQTT only (user's decision,
// 2026-12-19); the page says so (kb_platform_t.kinds).
#define MT_KINDS                                                                                     \
    (KB_KIND_BIT(KB_KIND_CLIMATE) | KB_KIND_BIT(KB_KIND_AIR_PURIFIER) | KB_KIND_BIT(KB_KIND_VENTILATOR) | \
     KB_KIND_BIT(KB_KIND_FAN))

// ---- Commissioning data -----------------------------------------------------

namespace {

constexpr uint32_t kIterations = 1000;

class BridgeCommissionableData : public chip::DeviceLayer::CommissionableDataProvider {
public:
    CHIP_ERROR Init(uint32_t passcode, uint16_t discriminator, const uint8_t salt[16])
    {
        mPasscode = passcode;
        mDiscriminator = discriminator;
        memcpy(mSalt, salt, sizeof(mSalt));
        chip::Crypto::Spake2pVerifier verifier;
        ReturnErrorOnFailure(verifier.Generate(kIterations, chip::ByteSpan(mSalt), mPasscode));
        chip::MutableByteSpan out(mVerifier);
        ReturnErrorOnFailure(verifier.Serialize(out));
        mVerifierLen = out.size();
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR GetSetupDiscriminator(uint16_t &d) override
    {
        d = mDiscriminator;
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR SetSetupDiscriminator(uint16_t) override { return CHIP_ERROR_NOT_IMPLEMENTED; }
    CHIP_ERROR GetSpake2pIterationCount(uint32_t &n) override
    {
        n = kIterations;
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR GetSpake2pSalt(chip::MutableByteSpan &buf) override
    {
        return chip::CopySpanToMutableSpan(chip::ByteSpan(mSalt), buf);
    }
    CHIP_ERROR GetSpake2pVerifier(chip::MutableByteSpan &buf, size_t &len) override
    {
        len = mVerifierLen;
        return chip::CopySpanToMutableSpan(chip::ByteSpan(mVerifier, mVerifierLen), buf);
    }
    CHIP_ERROR GetSetupPasscode(uint32_t &p) override
    {
        p = mPasscode;
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR SetSetupPasscode(uint32_t) override { return CHIP_ERROR_NOT_IMPLEMENTED; }

private:
    uint32_t mPasscode = 0;
    uint16_t mDiscriminator = 0;
    uint8_t mSalt[16] = {};
    uint8_t mVerifier[chip::Crypto::kSpake2p_VerifierSerialized_Length] = {};
    size_t mVerifierLen = 0;
};

// What the bridge tells controllers about itself in Basic Information: the
// maker, name and serial number it gives HomeKit, in place of the SDK's
// test values. Everything else comes from the SDK's own provider.
class BridgeInstanceInfo
    : public chip::DeviceLayer::Internal::GenericDeviceInstanceInfoProvider<chip::DeviceLayer::Internal::ESP32Config> {
public:
    BridgeInstanceInfo() : GenericDeviceInstanceInfoProvider(chip::DeviceLayer::ConfigurationManagerImpl::GetDefaultInstance())
    {
    }
    CHIP_ERROR GetVendorName(char *buf, size_t n) override { return copy("KazeBridge32", buf, n); }
    CHIP_ERROR GetProductName(char *buf, size_t n) override { return copy(kb_net_display_name(), buf, n); }
    CHIP_ERROR GetSerialNumber(char *buf, size_t n) override
    {
        uint8_t mac[6];
        kb_net_base_mac(mac);
        char serial[13];
        snprintf(serial, sizeof(serial), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
        return copy(serial, buf, n);
    }

private:
    static CHIP_ERROR copy(const char *s, char *buf, size_t n)
    {
        VerifyOrReturnError(strlen(s) < n, CHIP_ERROR_BUFFER_TOO_SMALL);
        strcpy(buf, s);
        return CHIP_NO_ERROR;
    }
};

// ---- Energy ------------------------------------------------------------------
//
// A unit that meters its own energy (caps.energy) is also an Electrical
// Sensor on its endpoint: Power Topology (TREE: the endpoint measures
// itself, and it has no children), Electrical Energy Measurement with the
// imported cumulative energy, and Electrical Power Measurement with the
// active power when the unit meters that too.

namespace EPM = ElectricalPowerMeasurement;
namespace EEM = ElectricalEnergyMeasurement;
using Nullable = chip::app::DataModel::Nullable<int64_t>;

// Only SET topology lists endpoints.
class TopologyDelegate : public PowerTopology::Delegate {
public:
    CHIP_ERROR GetAvailableEndpointAtIndex(size_t, chip::EndpointId &) override
    {
        return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
    }
    CHIP_ERROR GetActiveEndpointAtIndex(size_t, chip::EndpointId &) override
    {
        return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
    }
};

// The meters report in 10 W and 0.1 kWh steps (Daikin's); the accuracy
// says so as a fixed error.
const EPM::Structs::MeasurementAccuracyRangeStruct::Type kPowerRanges[] = {
    {.rangeMin = 0, .rangeMax = 20'000'000, .fixedMax = chip::MakeOptional(static_cast<int64_t>(10'000))},
};
const EPM::Structs::MeasurementAccuracyStruct::Type kPowerAccuracy = {
    .measurementType = EPM::MeasurementTypeEnum::kActivePower,
    .measured = true,
    .minMeasuredValue = 0,
    .maxMeasuredValue = 20'000'000, // mW
    .accuracyRanges = chip::app::DataModel::List<const EPM::Structs::MeasurementAccuracyRangeStruct::Type>(kPowerRanges),
};
const EEM::Structs::MeasurementAccuracyRangeStruct::Type kEnergyRanges[] = {
    {.rangeMin = 0, .rangeMax = 1'000'000'000'000, .fixedMax = chip::MakeOptional(static_cast<int64_t>(100'000))},
};
const EEM::Structs::MeasurementAccuracyStruct::Type kEnergyAccuracy = {
    .measurementType = EEM::MeasurementTypeEnum::kElectricalEnergy,
    .measured = true,
    .minMeasuredValue = 0,
    .maxMeasuredValue = 1'000'000'000'000, // mWh: a million kWh
    .accuracyRanges = chip::app::DataModel::List<const EEM::Structs::MeasurementAccuracyRangeStruct::Type>(kEnergyRanges),
};

// Active power only; everything else is null.
class PowerDelegate : public EPM::Delegate {
public:
    EPM::PowerModeEnum GetPowerMode() override { return EPM::PowerModeEnum::kAc; }
    uint8_t GetNumberOfMeasurementTypes() override { return 1; }
    CHIP_ERROR StartAccuracyRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR GetAccuracyByIndex(uint8_t i, EPM::Structs::MeasurementAccuracyStruct::Type &out) override
    {
        VerifyOrReturnError(i == 0, CHIP_ERROR_PROVIDER_LIST_EXHAUSTED);
        out = kPowerAccuracy;
        return CHIP_NO_ERROR;
    }
    CHIP_ERROR EndAccuracyRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR StartRangesRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR GetRangeByIndex(uint8_t, EPM::Structs::MeasurementRangeStruct::Type &) override
    {
        return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
    }
    CHIP_ERROR EndRangesRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR StartHarmonicCurrentsRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR GetHarmonicCurrentsByIndex(uint8_t, EPM::Structs::HarmonicMeasurementStruct::Type &) override
    {
        return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
    }
    CHIP_ERROR EndHarmonicCurrentsRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR StartHarmonicPhasesRead() override { return CHIP_NO_ERROR; }
    CHIP_ERROR GetHarmonicPhasesByIndex(uint8_t, EPM::Structs::HarmonicMeasurementStruct::Type &) override
    {
        return CHIP_ERROR_PROVIDER_LIST_EXHAUSTED;
    }
    CHIP_ERROR EndHarmonicPhasesRead() override { return CHIP_NO_ERROR; }
    Nullable none() { return Nullable(); }
    Nullable GetVoltage() override { return none(); }
    Nullable GetActiveCurrent() override { return none(); }
    Nullable GetReactiveCurrent() override { return none(); }
    Nullable GetApparentCurrent() override { return none(); }
    Nullable GetActivePower() override { return mActivePower; }
    Nullable GetReactivePower() override { return none(); }
    Nullable GetApparentPower() override { return none(); }
    Nullable GetRMSVoltage() override { return none(); }
    Nullable GetRMSCurrent() override { return none(); }
    Nullable GetRMSPower() override { return none(); }
    Nullable GetFrequency() override { return none(); }
    Nullable GetPowerFactor() override { return none(); }
    Nullable GetNeutralCurrent() override { return none(); }

    // With the stack lock held.
    void SetActivePower(Nullable v)
    {
        if (v != mActivePower) {
            mActivePower = v;
            MatterReportingAttributeChangeCallback(mEndpointId, EPM::Id, EPM::Attributes::ActivePower::Id);
        }
    }

private:
    Nullable mActivePower;
};

TopologyDelegate s_topology;

struct mt_unit_t {
    char id[KB_ID_LEN];
    uint16_t ep;
    kb_kind_t kind;
    bool removed;
    bool pushed;          // what was last reported, to report changes only
    volatile bool written; // a controller wrote a value: report the unit's own after it
    bool reachable;
    bool energy;          // the endpoint is an Electrical Sensor too
    bool rebuilt;         // built again for its energy meter, once at most
    PowerDelegate *power; // its active power, when it has it
    uint32_t shape;       // the thermostat's modes and limits when built
    uint16_t out_ep;      // its outdoor temperature sensor's endpoint, 0 = none
    bool out_full;        // refused one for want of endpoints (logged once)
    bool has_fw;          // the endpoint was built with a firmware version
    uint32_t details;     // the unit's details as last reported (kb_identity_hash)
    kb_state_t state;
};

enum q_type_t : uint8_t { Q_STATE, Q_UNITS };

struct q_item_t {
    uint8_t type;
    char id[KB_ID_LEN];
};

BridgeCommissionableData s_data;
node_t *s_node;
endpoint_t *s_aggregator;
mt_unit_t *s_units[CONFIG_KB_MAX_UNITS];
int s_n;
int s_parts; // part endpoints in use, MT_PARTS_MAX at most
QueueHandle_t s_q;
bool s_started;
uint32_t s_passcode;
uint16_t s_discriminator;

} // namespace

// The name in the bridge's commissionable announcement (DNS-SD "DN"), which
// controllers show while adding it; chip_project_config.h points the SDK at
// it. Filled in before Matter starts.
extern "C" char kb_matter_device_name[33];
char kb_matter_device_name[33];

static bool passcode_ok(uint32_t p)
{
    if (p == 0 || p > 99999998 || p == 12345678 || p == 87654321) {
        return false;
    }
    for (uint32_t d = 1; d <= 9; d++) {
        if (p == d * 11111111) {
            return false;
        }
    }
    return true;
}

static void hex_encode(const uint8_t *in, size_t n, char *out)
{
    for (size_t i = 0; i < n; i++) {
        sprintf(out + i * 2, "%02x", in[i]);
    }
}

static bool hex_decode(const char *in, uint8_t *out, size_t n)
{
    if (strlen(in) != n * 2) {
        return false;
    }
    for (size_t i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(in + i * 2, "%2x", &v) != 1) {
            return false;
        }
        out[i] = (uint8_t)v;
    }
    return true;
}

static esp_err_t load_codes(void)
{
    char pass[12], disc[8], salt_hex[40];
    uint8_t salt[16];
    if (kb_fctry_get_str("mt_pass", pass, sizeof(pass)) && kb_fctry_get_str("mt_disc", disc, sizeof(disc)) &&
        kb_fctry_get_str("mt_salt", salt_hex, sizeof(salt_hex)) && hex_decode(salt_hex, salt, sizeof(salt))) {
        s_passcode = (uint32_t)strtoul(pass, NULL, 10);
        s_discriminator = (uint16_t)(strtoul(disc, NULL, 10) & 0xFFF);
    } else {
        do {
            s_passcode = esp_random() % 100000000;
        } while (!passcode_ok(s_passcode));
        s_discriminator = (uint16_t)(esp_random() & 0xFFF);
        esp_fill_random(salt, sizeof(salt));
        snprintf(pass, sizeof(pass), "%08lu", (unsigned long)s_passcode);
        snprintf(disc, sizeof(disc), "%u", s_discriminator);
        hex_encode(salt, sizeof(salt), salt_hex);
        if (kb_fctry_set_str("mt_pass", pass) != ESP_OK || kb_fctry_set_str("mt_disc", disc) != ESP_OK ||
            kb_fctry_set_str("mt_salt", salt_hex) != ESP_OK) {
            ESP_LOGE(TAG, "Matter setup code could not be stored; it will change at the next start");
        }
        ESP_LOGI(TAG, "New Matter setup code made for this bridge");
    }
    if (!passcode_ok(s_passcode)) {
        return ESP_ERR_INVALID_STATE;
    }
    return s_data.Init(s_passcode, s_discriminator, salt) == CHIP_NO_ERROR ? ESP_OK : ESP_FAIL;
}

// ---- Mapping --------------------------------------------------------------------

static bool has_mode(const kb_unit_info_t *u, kb_mode_t m)
{
    return !u->caps_known || !u->caps.modes || (u->caps.modes & KB_MODE_BIT(m));
}

// Thermostat SystemMode: 0 off, 1 auto, 3 cool, 4 heat, 7 fan only, 8 dry.
// A mode the endpoint doesn't offer (Heat set from the remote on a unit
// marked as cooling only) shows as Cool, or Heat on a unit without it.
static uint8_t system_mode(const kb_unit_info_t *u)
{
    const kb_state_t *st = &u->state;
    if (!st->power) {
        return 0;
    }
    switch ((kb_mode_t)st->mode) {
    case KB_MODE_AUTO:
        if (has_mode(u, KB_MODE_AUTO)) {
            return 1;
        }
        break;
    case KB_MODE_COOL:
        if (has_mode(u, KB_MODE_COOL)) {
            return 3;
        }
        break;
    case KB_MODE_HEAT:
        if (has_mode(u, KB_MODE_HEAT)) {
            return 4;
        }
        break;
    case KB_MODE_FAN:
        return 7;
    case KB_MODE_DRY:
        return 8;
    default:
        return 1;
    }
    return has_mode(u, KB_MODE_COOL) ? 3 : 4;
}

static int16_t centi(float c)
{
    return (int16_t)lroundf(c * 100);
}

static float setpoint_for(const kb_unit_info_t *u, kb_mode_t m)
{
    float v = u->state.setpoint[m];
    if (isnan(v)) {
        v = kb_state_setpoint(&u->state);
    }
    if (isnan(v)) {
        v = m == KB_MODE_HEAT ? 22 : 26;
    }
    return kb_caps_clamp_setpoint(&u->caps, v);
}

static mt_unit_t *find_unit(const char *id)
{
    for (int i = 0; i < s_n; i++) {
        if (!strcmp(s_units[i]->id, id)) {
            return s_units[i];
        }
    }
    return NULL;
}

// Writes from controllers. Called on the Matter thread with the stack lock.
static esp_err_t on_attribute(attribute::callback_type_t type, uint16_t endpoint_id, uint32_t cluster_id,
                              uint32_t attribute_id, esp_matter_attr_val_t *val, void *priv)
{
    if (type != attribute::PRE_UPDATE || !priv) {
        return ESP_OK;
    }
    mt_unit_t *m = static_cast<mt_unit_t *>(priv);
    if (m->removed) {
        return ESP_ERR_NOT_FOUND;
    }
    kb_change_t c;
    kb_change_init(&c);
    if (cluster_id == Thermostat::Id) {
        switch (attribute_id) {
        case Thermostat::Attributes::SystemMode::Id: {
            uint8_t sm = val->val.u8;
            c.mask |= KB_CHG_POWER;
            c.power = sm != 0;
            static const struct {
                uint8_t sm;
                kb_mode_t mode;
            } map[] = {{1, KB_MODE_AUTO}, {3, KB_MODE_COOL}, {4, KB_MODE_HEAT}, {7, KB_MODE_FAN}, {8, KB_MODE_DRY}};
            for (const auto &e : map) {
                if (e.sm == sm) {
                    c.mask |= KB_CHG_MODE;
                    c.mode = (uint8_t)e.mode;
                }
            }
            if (sm == 1 || sm == 3 || sm == 4) {
                kb_unit_info_t *u = static_cast<kb_unit_info_t *>(malloc(sizeof(kb_unit_info_t)));
                if (u && kb_core_unit_find(m->id, u) && u->caps_known && kb_caps_air_only(&u->caps)) {
                    c.mask &= ~KB_CHG_MODE;
                }
                free(u);
            }
            break;
        }
        case Thermostat::Attributes::OccupiedCoolingSetpoint::Id:
        case Thermostat::Attributes::OccupiedHeatingSetpoint::Id: {
            kb_unit_info_t *u = static_cast<kb_unit_info_t *>(malloc(sizeof(kb_unit_info_t)));
            if (!u || !kb_core_unit_find(m->id, u)) {
                free(u);
                return ESP_ERR_NOT_FOUND;
            }
            bool cool = attribute_id == Thermostat::Attributes::OccupiedCoolingSetpoint::Id;
            kb_mode_t now = (kb_mode_t)u->state.mode;
            c.mask |= KB_CHG_SETPOINT;
            c.setpoint_mode = (uint8_t)(now == KB_MODE_AUTO ? KB_MODE_AUTO : cool ? KB_MODE_COOL : KB_MODE_HEAT);
            c.setpoint = kb_caps_clamp_setpoint(&u->caps, val->val.i16 / 100.0f);
            free(u);
            break;
        }
        default:
            return ESP_OK;
        }
    } else if (cluster_id == FanControl::Id && attribute_id == FanControl::Attributes::FanMode::Id) {
        c.mask |= KB_CHG_POWER;
        c.power = val->val.u8 != 0;
    } else {
        return ESP_OK;
    }
    (void)endpoint_id;
    esp_err_t err = kb_core_command(m->id, &c, NULL, NULL);
    if (err == ESP_OK) {
        // The attribute takes the value now. If the unit refuses it, its
        // state doesn't change and nothing else would correct the home app.
        m->written = true;
    }
    return err == ESP_OK ? ESP_OK : ESP_FAIL;
}

static esp_err_t on_identify(identification::callback_type_t type, uint16_t endpoint_id, uint8_t effect_id,
                             uint8_t effect_variant, void *priv)
{
    (void)type;
    (void)effect_id;
    (void)effect_variant;
    (void)priv;
    ESP_LOGI(TAG, "Identify requested on endpoint %u", endpoint_id);
    return ESP_OK;
}

// ---- Endpoints -------------------------------------------------------------------

// The Electrical Sensor parts, for a unit with an energy meter.
static void add_energy(mt_unit_t *m, endpoint_t *ep, const kb_caps_t *c)
{
    endpoint::electrical_sensor::config_t ec;
    ec.power_topology.feature_flags = cluster::power_topology::feature::tree_topology::get_id();
    ec.power_topology.delegate = &s_topology;
    auto &eem = ec.with_electrical_energy_measurement();
    eem.feature_flags = cluster::electrical_energy_measurement::feature::imported_energy::get_id() |
                        cluster::electrical_energy_measurement::feature::cumulative_energy::get_id();
    if (c->power_meter) {
        m->power = new (std::nothrow) PowerDelegate();
        if (m->power) {
            auto &epm = ec.with_electrical_power_measurement();
            epm.feature_flags = cluster::electrical_power_measurement::feature::alternating_current::get_id();
            epm.delegate = m->power;
        }
    }
    if (endpoint::electrical_sensor::add(ep, &ec) != ESP_OK) {
        delete m->power;
        m->power = NULL;
        return;
    }
    m->energy = true;
}

// Before the endpoint is destroyed. esp-matter deletes the power cluster's
// instance then without taking it out of the data model's registry (its
// shutdown callback is empty, and so is the instance's destructor), which
// would leave the registry pointing at freed memory. The other two clusters
// unregister themselves.
static void energy_stop(mt_unit_t *m, endpoint_t *ep)
{
    if (!m->power) {
        return;
    }
    lock::ScopedChipStackLock lock(portMAX_DELAY);
    cluster_t *cl = cluster::get(ep, EPM::Id);
    auto *in = cl ? static_cast<EPM::Instance *>(cluster::get_delegate_managed_instance(cl)) : NULL;
    if (in) {
        in->Shutdown();
    }
}

// After the endpoint is enabled, which constructs the energy cluster.
static void energy_started(mt_unit_t *m)
{
    if (!m->energy) {
        return;
    }
    lock::ScopedChipStackLock lock(portMAX_DELAY);
    CHIP_ERROR err = EEM::SetMeasurementAccuracy(m->ep, kEnergyAccuracy);
    if (err != CHIP_NO_ERROR) {
        ESP_LOGW(TAG, "Endpoint %u: energy accuracy not set: %" CHIP_ERROR_FORMAT, m->ep, err.Format());
    }
}

static endpoint_t *new_endpoint(mt_unit_t *m, const kb_unit_info_t *u, uint16_t resume_ep)
{
    uint8_t flags = ENDPOINT_FLAG_DESTROYABLE | ENDPOINT_FLAG_BRIDGE;
    endpoint::bridged_node::config_t bc;
    strlcpy(bc.bridged_device_basic_information.unique_id, u->id, sizeof(bc.bridged_device_basic_information.unique_id));
    // bridged_node's create and resume give the endpoint its Descriptor
    // cluster; add() alone does not, and without a Descriptor controllers
    // see the endpoint in the Aggregator's parts but not what it is, so
    // Apple Home showed the bridge with no devices (0.3.0 and earlier).
    endpoint_t *ep = resume_ep ? endpoint::bridged_node::resume(s_node, &bc, flags, resume_ep, m) : NULL;
    if (!ep) {
        ep = endpoint::bridged_node::create(s_node, &bc, flags, m);
    }
    if (!ep) {
        return NULL;
    }
    cluster_t *info = cluster::get(ep, BridgedDeviceBasicInformation::Id);
    if (info) {
        namespace attrs = cluster::bridged_device_basic_information::attribute;
        char name[33];
        kb_utf8_cut(name, sizeof(name), u->name);
        attrs::create_node_label(info, name, strlen(name));
        // The device's own details. Its version as it writes it; a unit
        // that gives none has no such attribute (unlike in HomeKit, it is
        // optional here).
        kb_identity_t id;
        kb_unit_identity(u, &id);
        attrs::create_vendor_name(info, id.maker, strlen(id.maker));
        attrs::create_product_name(info, id.model, strlen(id.model));
        attrs::create_serial_number(info, id.serial, strlen(id.serial));
        m->has_fw = id.firmware[0] != '\0';
        if (m->has_fw) {
            attrs::create_software_version_string(info, id.firmware, strlen(id.firmware));
        }
        m->details = kb_identity_hash(&id);
        ESP_LOGI(TAG, "%s: maker %s, model %s, firmware %s", u->name, id.maker, id.model, m->has_fw ? id.firmware : "unknown");
    }

    if (u->kind == KB_KIND_AIR_PURIFIER) {
        endpoint::air_purifier::config_t pc;
        pc.fan_control.fan_mode = u->state.power ? 3 : 0;
        pc.fan_control.fan_mode_sequence = 5; // off, high
        endpoint::air_purifier::add(ep, &pc);
    } else if (u->kind == KB_KIND_VENTILATOR || u->kind == KB_KIND_FAN) {
        endpoint::fan::config_t fc;
        fc.fan_control.fan_mode = u->state.power ? 3 : 0;
        fc.fan_control.fan_mode_sequence = 5; // off, high
        endpoint::fan::add(ep, &fc);
    } else {
        const kb_caps_t *c = &u->caps;
        bool heat = has_mode(u, KB_MODE_HEAT), cool = has_mode(u, KB_MODE_COOL), aut = has_mode(u, KB_MODE_AUTO);
        if (!heat && !cool) {
            // A thermostat has to do one of them. A unit that only moves air
            // (kb_caps_air_only) never offers heat.
            cool = true;
            heat = aut;
        }
        endpoint::thermostat::config_t tc;
        tc.thermostat.local_temperature =
            isnan(u->state.room_temp) ? nullable<int16_t>() : nullable<int16_t>(centi(u->state.room_temp));
        tc.thermostat.feature_flags = (heat ? cluster::thermostat::feature::heating::get_id() : 0) |
                                      (cool ? cluster::thermostat::feature::cooling::get_id() : 0) |
                                      (aut && heat && cool ? cluster::thermostat::feature::auto_mode::get_id() : 0);
        tc.thermostat.control_sequence_of_operation = heat && cool ? 4 : cool ? 0 : 2;
        tc.thermostat.system_mode = system_mode(u);
        tc.thermostat.features.heating.occupied_heating_setpoint = centi(setpoint_for(u, KB_MODE_HEAT));
        tc.thermostat.features.cooling.occupied_cooling_setpoint = centi(setpoint_for(u, KB_MODE_COOL));
        tc.thermostat.features.auto_mode.min_setpoint_dead_band = 0;
        endpoint::thermostat::add(ep, &tc);
        cluster_t *th = cluster::get(ep, Thermostat::Id);
        if (th) {
            int16_t lo = centi(c->setpoint_min), hi = centi(c->setpoint_max);
            if (heat) {
                cluster::thermostat::attribute::create_abs_min_heat_setpoint_limit(th, lo);
                cluster::thermostat::attribute::create_abs_max_heat_setpoint_limit(th, hi);
                cluster::thermostat::attribute::create_min_heat_setpoint_limit(th, lo);
                cluster::thermostat::attribute::create_max_heat_setpoint_limit(th, hi);
            }
            if (cool) {
                cluster::thermostat::attribute::create_abs_min_cool_setpoint_limit(th, lo);
                cluster::thermostat::attribute::create_abs_max_cool_setpoint_limit(th, hi);
                cluster::thermostat::attribute::create_min_cool_setpoint_limit(th, lo);
                cluster::thermostat::attribute::create_max_cool_setpoint_limit(th, hi);
            }
        }
    }
    if (u->caps.energy) {
        add_energy(m, ep, &u->caps);
    }
    endpoint::set_parent_endpoint(ep, s_aggregator);
    return ep;
}

// What a thermostat is built with: the modes it offers and its limits. A
// change (a unit marked as cooling only, or limits first read) builds the
// endpoint again. 0 for other kinds, and while the capabilities are not
// known.
static uint32_t shape_of(const kb_unit_info_t *u)
{
    if (u->kind != KB_KIND_CLIMATE || !u->caps_known) {
        return 0;
    }
    uint32_t v[] = {(uint32_t)has_mode(u, KB_MODE_HEAT) | (uint32_t)has_mode(u, KB_MODE_COOL) << 1 |
                        (uint32_t)has_mode(u, KB_MODE_AUTO) << 2,
                    (uint32_t)(uint16_t)centi(u->caps.setpoint_min), (uint32_t)(uint16_t)centi(u->caps.setpoint_max)};
    uint32_t h = 2166136261u;
    for (uint32_t x : v) {
        h = (h ^ x) * 16777619u;
    }
    return h | 1u;
}

// A part's UniqueID: the part's name, then the unit's ID, or a hash of it
// where both don't fit in 32 characters, so two parts never share one.
static void part_unique_id(const char *part, const char *id, char *out, size_t n)
{
    size_t lp = strlen(part), li = strlen(id);
    if (lp + 1 + li < n) {
        memcpy(out, part, lp);
        out[lp] = ':';
        memcpy(out + lp + 1, id, li + 1);
        return;
    }
    uint64_t h = 14695981039346656037ull;
    for (const char *c = id; *c; c++) {
        h = (h ^ (uint8_t)*c) * 1099511628211ull;
    }
    snprintf(out, n, "%s:%016llx", part, (unsigned long long)h);
}

// The outdoor temperature as a device of its own, for a unit whose page
// turned it on: an endpoint from the parts' budget, never a unit's. The
// same ID as last time, so a controller sees the same sensor again.
static void outdoor_add(mt_unit_t *m, const kb_unit_info_t *u)
{
    if (s_parts >= MT_PARTS_MAX) {
        if (!m->out_full) {
            ESP_LOGW(TAG, "%s: no room for its outdoor temperature (%d sensors at most)", u->name, MT_PARTS_MAX);
            m->out_full = true;
        }
        return;
    }
    uint8_t flags = ENDPOINT_FLAG_DESTROYABLE | ENDPOINT_FLAG_BRIDGE;
    endpoint::bridged_node::config_t bc;
    part_unique_id("outdoor", u->id, bc.bridged_device_basic_information.unique_id,
                   sizeof(bc.bridged_device_basic_information.unique_id));
    endpoint_t *ep =
        u->endpoint_outdoor ? endpoint::bridged_node::resume(s_node, &bc, flags, u->endpoint_outdoor, NULL) : NULL;
    if (!ep) {
        ep = endpoint::bridged_node::create(s_node, &bc, flags, NULL);
    }
    if (!ep) {
        ESP_LOGW(TAG, "%s: no endpoint for its outdoor temperature", u->name);
        return;
    }
    cluster_t *info = cluster::get(ep, BridgedDeviceBasicInformation::Id);
    if (info) {
        // The unit's name and the device's own name for the sensor, else
        // an English one, as the unit's other names.
        char full[KB_NAME_LEN + 40], name[33];
        snprintf(full, sizeof(full), "%s %s", u->name, u->caps.name_outdoor[0] ? u->caps.name_outdoor : "Outdoor");
        kb_utf8_cut(name, sizeof(name), full);
        cluster::bridged_device_basic_information::attribute::create_node_label(info, name, strlen(name));
    }
    endpoint::temperature_sensor::config_t tc; // its reading comes with push_state
    endpoint::temperature_sensor::add(ep, &tc);
    endpoint::set_parent_endpoint(ep, s_aggregator);
    uint16_t id = endpoint::get_id(ep);
    if (endpoint::enable(ep) != ESP_OK) {
        ESP_LOGW(TAG, "%s: endpoint %u for its outdoor temperature couldn't be enabled", u->name, id);
        endpoint::destroy(s_node, ep);
        return;
    }
    if (id != u->endpoint_outdoor) {
        kb_core_unit_set_endpoint_outdoor(u->id, id);
    }
    m->out_ep = id;
    m->out_full = false;
    m->pushed = false; // its reachability and reading with the next state
    s_parts++;
    ESP_LOGI(TAG, "%s: outdoor temperature is endpoint %u", u->name, id);
}

static void outdoor_remove(mt_unit_t *m)
{
    if (!m->out_ep) {
        return;
    }
    endpoint_t *ep = endpoint::get(s_node, m->out_ep);
    if (ep) {
        endpoint::destroy(s_node, ep);
    }
    ESP_LOGI(TAG, "Endpoint %u removed", m->out_ep);
    m->out_ep = 0;
    s_parts--;
}

// Whether the unit's outdoor temperature sensor should exist.
static bool outdoor_wanted(const kb_unit_info_t *u, const mt_unit_t *m);

static void add_unit(const kb_unit_info_t *u)
{
    if (!u->supported || s_n >= CONFIG_KB_MAX_UNITS || find_unit(u->id)) {
        return;
    }
    if (!(MT_KINDS & KB_KIND_BIT(u->kind))) {
        ESP_LOGI(TAG, "%s: no Matter device type for this kind of unit", u->name);
        return;
    }
    mt_unit_t *m = static_cast<mt_unit_t *>(calloc(1, sizeof(mt_unit_t)));
    if (!m) {
        return;
    }
    strlcpy(m->id, u->id, sizeof(m->id));
    m->kind = u->kind;
    // As in esp-matter's bridge example: creating, enabling, reporting and
    // destroying take the stack lock themselves, and it is not recursive.
    endpoint_t *ep = new_endpoint(m, u, u->endpoint);
    if (!ep) {
        ESP_LOGW(TAG, "%s: no endpoint for it", u->name);
        delete m->power;
        free(m);
        return;
    }
    m->ep = endpoint::get_id(ep);
    if (m->ep != u->endpoint) {
        kb_core_unit_set_endpoint(u->id, m->ep);
    }
    if (endpoint::enable(ep) != ESP_OK) {
        // Not in the data model, so controllers would never see it.
        ESP_LOGW(TAG, "%s: endpoint %u couldn't be enabled", u->name, m->ep);
        energy_stop(m, ep);
        endpoint::destroy(s_node, ep);
        delete m->power;
        free(m);
        return;
    }
    energy_started(m);
    m->shape = shape_of(u);
    s_units[s_n++] = m;
    ESP_LOGI(TAG, "%s is endpoint %u%s", u->name, m->ep, m->energy ? ", with its energy" : "");
}

// Endpoints are built from the capabilities known when they are made, kept
// from the last start, and built again on the same ID when they change:
// when a poll first finds a unit's energy meter (the first start of a
// version that reads it), with the Electrical Sensor parts, once, since a
// meter that goes missing later leaves them in place; and when the
// thermostat's modes or limits change (shape_of); and when a unit first
// gives its firmware version, which the endpoint was built without.
static bool rebuild(int i, const kb_unit_info_t *u, bool for_energy)
{
    mt_unit_t *m = s_units[i];
    if (for_energy) {
        m->rebuilt = true;
    }
    m->shape = shape_of(u);
    endpoint_t *ep = endpoint::get(s_node, m->ep);
    if (ep) {
        energy_stop(m, ep);
        endpoint::destroy(s_node, ep);
    }
    delete m->power;
    m->power = NULL;
    m->energy = false;
    m->pushed = false;
    ep = new_endpoint(m, u, m->ep);
    if (!ep || endpoint::get_id(ep) != m->ep || endpoint::enable(ep) != ESP_OK) {
        // Gone from the data model: the next change of units adds it again.
        ESP_LOGW(TAG, "%s: endpoint %u couldn't be built again", u->name, m->ep);
        if (ep) {
            energy_stop(m, ep);
            endpoint::destroy(s_node, ep);
        }
        delete m->power;
        outdoor_remove(m);
        s_units[i] = s_units[--s_n];
        free(m);
        return false;
    }
    energy_started(m);
    ESP_LOGI(TAG, "%s: endpoint %u built again%s", u->name, m->ep, m->energy ? ", with its energy" : "");
    return true;
}

static void remove_at(int i)
{
    mt_unit_t *m = s_units[i];
    s_units[i] = s_units[--s_n];
    m->removed = true;
    outdoor_remove(m);
    endpoint_t *ep = endpoint::get(s_node, m->ep);
    if (ep) {
        energy_stop(m, ep);
        endpoint::destroy(s_node, ep);
    }
    // The power cluster's instance goes with the endpoint; its delegate after.
    delete m->power;
    free(m);
}

static void report(uint16_t ep, uint32_t cluster, uint32_t attr, esp_matter_attr_val_t v)
{
    attribute::report(ep, cluster, attr, &v);
}

// Neither call below takes the stack lock itself, unlike attribute::report.
static void push_energy(mt_unit_t *m, const kb_state_t *st)
{
    lock::ScopedChipStackLock lock(portMAX_DELAY);
    if (m->power) {
        m->power->SetActivePower(isnan(st->power_w) ? Nullable() : Nullable(llroundf(st->power_w * 1000.0f)));
    }
    if (isnan(st->energy_wh)) {
        return;
    }
    EEM::Structs::EnergyMeasurementStruct::Type e;
    e.energy = llround(st->energy_wh * 1000.0); // mWh
    uint32_t epoch;
    if (chip::System::Clock::GetClock_MatterEpochS(epoch) == CHIP_NO_ERROR) {
        e.endTimestamp.SetValue(epoch);
    }
    e.endSystime.SetValue(static_cast<uint64_t>(chip::System::SystemClock().GetMonotonicMilliseconds64().count()));
    EEM::NotifyCumulativeEnergyMeasured(m->ep, chip::app::DataModel::MakeNullable(e), chip::app::DataModel::NullNullable);
}

// The SDK's Temperature Measurement cluster owns its reading: it takes none
// from the endpoint's configuration, and the data model refuses to set the
// read-only attribute. The cluster takes it through its own call, which
// reports it only when it changes.
static void push_outdoor(const mt_unit_t *m, const kb_state_t *st)
{
    chip::app::DataModel::Nullable<int16_t> t;
    if (!isnan(st->outdoor_temp)) {
        t.SetNonNull(centi(st->outdoor_temp));
    }
    lock::ScopedChipStackLock lock(portMAX_DELAY);
    CHIP_ERROR err = TemperatureMeasurement::SetMeasuredValue(m->out_ep, t);
    if (err != CHIP_NO_ERROR) {
        ESP_LOGW(TAG, "Endpoint %u: outdoor temperature not set: %" CHIP_ERROR_FORMAT, m->out_ep, err.Format());
    }
}

static void push_state(mt_unit_t *m, const kb_unit_info_t *u)
{
    bool reachable = u->health.state != KB_HEALTH_OFFLINE;
    if (!m->pushed || reachable != m->reachable) {
        report(m->ep, BridgedDeviceBasicInformation::Id, BridgedDeviceBasicInformation::Attributes::Reachable::Id,
               esp_matter_bool(reachable));
        if (m->out_ep) {
            report(m->out_ep, BridgedDeviceBasicInformation::Id,
                   BridgedDeviceBasicInformation::Attributes::Reachable::Id, esp_matter_bool(reachable));
        }
    }
    bool same = m->pushed && !m->written && memcmp(&m->state, &u->state, sizeof(kb_state_t)) == 0;
    m->written = false;
    m->pushed = true;
    m->reachable = reachable;
    if (!u->state_valid || same) {
        return;
    }
    m->state = u->state;
    const kb_state_t *st = &u->state;
    if (m->energy) {
        push_energy(m, st);
    }
    if (m->out_ep) {
        push_outdoor(m, st);
    }
    if (m->kind == KB_KIND_AIR_PURIFIER || m->kind == KB_KIND_VENTILATOR || m->kind == KB_KIND_FAN) {
        report(m->ep, FanControl::Id, FanControl::Attributes::FanMode::Id, esp_matter_enum8(st->power ? 3 : 0));
        // The SDK's Fan Control cluster owns PercentCurrent, a read-only
        // attribute the data model refuses to set; the cluster takes it
        // from the application through its own call, which reports it
        // only when it changes.
        lock::ScopedChipStackLock lock(portMAX_DELAY);
        auto *fan = FanControl::FindClusterOnEndpoint(m->ep);
        if (fan) {
            fan->SetPercentCurrent(st->power ? 100 : 0);
        }
        return;
    }
    report(m->ep, Thermostat::Id, Thermostat::Attributes::LocalTemperature::Id,
           esp_matter_nullable_int16(isnan(st->room_temp) ? nullable<int16_t>()
                                                          : nullable<int16_t>(centi(st->room_temp))));
    report(m->ep, Thermostat::Id, Thermostat::Attributes::SystemMode::Id, esp_matter_enum8(system_mode(u)));
    if (has_mode(u, KB_MODE_COOL)) {
        report(m->ep, Thermostat::Id, Thermostat::Attributes::OccupiedCoolingSetpoint::Id,
               esp_matter_int16(centi(setpoint_for(u, KB_MODE_COOL))));
    }
    if (has_mode(u, KB_MODE_HEAT)) {
        report(m->ep, Thermostat::Id, Thermostat::Attributes::OccupiedHeatingSetpoint::Id,
               esp_matter_int16(centi(setpoint_for(u, KB_MODE_HEAT))));
    }
}

// Once the person turned it on (Matter shows it only then) and the unit
// reported an outdoor temperature. Then it stays, across restarts too
// (its endpoint ID is kept), while the reading is missing: an outdoor
// unit that stops reporting for a while makes some integrations drop the
// capability, and a controller would take a removed endpoint for a device
// gone from the home. It reports null meanwhile; only the person's choice
// or the unit's removal takes it away.
static bool outdoor_wanted(const kb_unit_info_t *u, const mt_unit_t *m)
{
    if (!(u->show_on & KB_SHOW_OUTDOOR)) {
        return false;
    }
    return m->out_ep || u->endpoint_outdoor ||
           (u->caps_known &&
            (kb_platform_parts(kb_matter_platform(), u->kind, &u->caps, u->show_on, u->show_off) & KB_SHOW_OUTDOOR));
}

// The unit's details where they changed (a device updated, or details first
// read by a poll).
static void push_details(mt_unit_t *m, const kb_unit_info_t *u)
{
    kb_identity_t id;
    kb_unit_identity(u, &id);
    uint32_t hash = kb_identity_hash(&id);
    if (hash == m->details) {
        return;
    }
    m->details = hash;
    namespace Attr = BridgedDeviceBasicInformation::Attributes;
    const struct {
        uint32_t attr;
        char *text;
    } parts[] = {{Attr::VendorName::Id, id.maker},
                 {Attr::ProductName::Id, id.model},
                 {Attr::SerialNumber::Id, id.serial},
                 {Attr::SoftwareVersionString::Id, id.firmware}};
    for (const auto &p : parts) {
        if (p.attr != Attr::SoftwareVersionString::Id || p.text[0]) {
            report(m->ep, BridgedDeviceBasicInformation::Id, p.attr, esp_matter_char_str(p.text, strlen(p.text)));
        }
    }
}

// The unit's state to its endpoints: the unit's, built again first when its
// energy meter has just appeared, its thermostat changed or it first gave
// its firmware version, and its outdoor sensor's, added or removed as the
// person chose.
static void refresh(int i, const kb_unit_info_t *u)
{
    mt_unit_t *m = s_units[i];
    bool energy = u->state_valid && u->caps.energy && !m->energy && !m->rebuilt;
    bool shape = u->caps_known && shape_of(u) != m->shape;
    bool firmware = u->firmware[0] && !m->has_fw;
    if ((energy || shape || firmware) && !rebuild(i, u, energy)) {
        return;
    }
    push_details(m, u);
    bool out = outdoor_wanted(u, m);
    if (out && !m->out_ep) {
        outdoor_add(m, u);
    } else if (!out && m->out_ep) {
        outdoor_remove(m);
    }
    push_state(m, u);
}

static void sync_units(void)
{
    kb_unit_info_t *u = static_cast<kb_unit_info_t *>(malloc(sizeof(kb_unit_info_t)));
    if (!u) {
        return;
    }
    for (int i = 0; i < s_n;) {
        if (!kb_core_unit_find(s_units[i]->id, u)) {
            ESP_LOGI(TAG, "Endpoint %u removed", s_units[i]->ep);
            remove_at(i);
        } else {
            i++;
        }
    }
    for (int i = 0; i < kb_core_unit_count(); i++) {
        if (kb_core_unit_get(i, u)) {
            add_unit(u);
        }
    }
    free(u);
}

static void push_all(void)
{
    kb_unit_info_t *u = static_cast<kb_unit_info_t *>(malloc(sizeof(kb_unit_info_t)));
    for (int i = 0; u && i < s_n; i++) {
        if (kb_core_unit_find(s_units[i]->id, u)) {
            refresh(i, u);
        }
    }
    free(u);
}

static void matter_task(void *arg)
{
    (void)arg;
    sync_units();
    // A first answer may have come before the subscription.
    push_all();
    q_item_t it;
    while (xQueueReceive(s_q, &it, portMAX_DELAY) == pdTRUE) {
        if (it.type == Q_UNITS) {
            sync_units();
            push_all();
            continue;
        }
        int i = 0;
        while (i < s_n && strcmp(s_units[i]->id, it.id)) {
            i++;
        }
        kb_unit_info_t *u = static_cast<kb_unit_info_t *>(malloc(sizeof(kb_unit_info_t)));
        if (i < s_n && u && kb_core_unit_find(it.id, u)) {
            refresh(i, u);
        }
        free(u);
    }
}

static void on_core(kb_event_t ev, const char *unit_id, void *ctx)
{
    (void)ctx;
    q_item_t it = {};
    if ((ev == KB_EV_STATE || ev == KB_EV_HEALTH) && unit_id) {
        it.type = Q_STATE;
        strlcpy(it.id, unit_id, sizeof(it.id));
    } else if (ev == KB_EV_UNITS) {
        it.type = Q_UNITS;
    } else {
        return;
    }
    xQueueSend(s_q, &it, 0);
}

// Let a controller commission the bridge, unless it already can. Matter
// opens the window by itself only at a start without fabrics; a bridge
// that keeps a fabric (Apple keeps one per iPhone after the bridge is
// removed from Home) could otherwise never be added again. Called with
// the stack lock held.
static void open_pairing(const char *why)
{
    chip::CommissioningWindowManager &w = chip::Server::GetInstance().GetCommissioningWindowManager();
    if (w.IsCommissioningWindowOpen()) {
        return;
    }
    CHIP_ERROR e = w.OpenBasicCommissioningWindow(chip::System::Clock::Seconds32(PAIRING_WINDOW_S));
    if (e == CHIP_NO_ERROR) {
        ESP_LOGI(TAG, "Pairing open for %d minutes (%s)", PAIRING_WINDOW_S / 60, why);
    } else {
        ESP_LOGW(TAG, "Pairing could not be opened: %" CHIP_ERROR_FORMAT, e.Format());
    }
}

static void on_event(const ChipDeviceEvent *event, intptr_t arg)
{
    (void)arg;
    switch (event->Type) {
    case chip::DeviceLayer::DeviceEventType::kCommissioningComplete:
        ESP_LOGI(TAG, "Commissioning complete");
        break;
    case chip::DeviceLayer::DeviceEventType::kFabricRemoved:
        ESP_LOGI(TAG, "A controller was removed");
        if (chip::Server::GetInstance().GetFabricTable().FabricCount() == 0) {
            open_pairing("no controller left");
        }
        break;
    case chip::DeviceLayer::DeviceEventType::kDnssdInitialized:
        kb_net_mdns_delegate();
        break;
    default:
        break;
    }
}

// ---- Platform ---------------------------------------------------------------------

static esp_err_t mt_start(void)
{
    if (s_started) {
        return ESP_OK;
    }
    esp_err_t err = load_codes();
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Matter setup code could not be prepared");
        return err;
    }
    // One line for every attribute reported, changed or not, which with a few
    // units would push everything else out of the log within minutes.
    esp_log_level_set("esp_matter_attribute", ESP_LOG_WARN);
    // And two for every router advertisement, several a minute where a Thread
    // border router is on the network.
    esp_log_level_set("ROUTE_HOOK", ESP_LOG_WARN);
    set_custom_commissionable_data_provider(&s_data);
    static BridgeInstanceInfo info;
    set_custom_device_instance_info_provider(&info);
    strlcpy(kb_matter_device_name, kb_net_display_name(), sizeof(kb_matter_device_name));
    node::config_t cfg;
    s_node = node::create(&cfg, on_attribute, on_identify);
    if (!s_node) {
        return ESP_ERR_NO_MEM;
    }
    endpoint::aggregator::config_t ac;
    s_aggregator = endpoint::aggregator::create(s_node, &ac, ENDPOINT_FLAG_NONE, NULL);
    if (!s_aggregator) {
        return ESP_ERR_NO_MEM;
    }
    err = esp_matter::start(on_event);
    if (err != ESP_OK) {
        ESP_LOGE(TAG, "Matter failed to start");
        return err;
    }
    s_started = true;
    kb_net_mdns_delegate();
    s_q = xQueueCreate(24, sizeof(q_item_t));
    kb_core_subscribe(on_core, NULL);
    xTaskCreate(matter_task, "kb_matter", 5120, NULL, 4, NULL);
    ESP_LOGI(TAG, "Matter bridge started");
    return ESP_OK;
}

// Apple Home commissions twice for each home: one fabric for the home
// (Apple, 0x1349) and one for the iPhone's own list of Matter accessories
// (Apple Keychain, 0x1384, under Settings, General, Matter Accessories).
// The page counts them as one ecosystem while both are there.
static constexpr uint16_t kVidApple = 0x1349;
static constexpr uint16_t kVidAppleKeychain = 0x1384;

static int ecosystems(const chip::FabricTable &table)
{
    bool apple = false;
    for (const chip::FabricInfo &f : table) {
        apple = apple || static_cast<uint16_t>(f.GetVendorId()) == kVidApple;
    }
    int n = 0;
    for (const chip::FabricInfo &f : table) {
        n += apple && static_cast<uint16_t>(f.GetVendorId()) == kVidAppleKeychain ? 0 : 1;
    }
    return n;
}

static int mt_controllers(void)
{
    if (!s_started) {
        return 0;
    }
    lock::ScopedChipStackLock lock(portMAX_DELAY);
    return ecosystems(chip::Server::GetInstance().GetFabricTable());
}

static esp_err_t mt_pairing(kb_pairing_t *out)
{
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    chip::RendezvousInformationFlags flags(chip::RendezvousInformationFlag::kOnNetwork);
    char manual[24] = "";
    char qr[48] = "";
    {
        lock::ScopedChipStackLock lock(portMAX_DELAY);
        // Whoever is shown the code can use it: the page asks again every
        // few seconds while it shows the code, so pairing stays open as
        // long as the code is on screen and closes by itself after that.
        open_pairing("pairing code shown");
        chip::MutableCharSpan m(manual, sizeof(manual) - 1);
        if (GetManualPairingCode(m, flags) == CHIP_NO_ERROR) {
            manual[m.size()] = '\0';
        }
        chip::MutableCharSpan q(qr, sizeof(qr) - 1);
        if (GetQRCode(q, flags) == CHIP_NO_ERROR) {
            qr[q.size()] = '\0';
        }
        const chip::FabricTable &table = chip::Server::GetInstance().GetFabricTable();
        for (const chip::FabricInfo &f : table) {
            if (out->n_list >= KB_PAIRINGS_MAX) {
                break;
            }
            kb_pairing_entry_t *e = &out->list[out->n_list++];
            e->id = f.GetFabricIndex();
            e->vendor_id = static_cast<uint16_t>(f.GetVendorId());
            chip::CharSpan label = f.GetFabricLabel();
            size_t n = label.size() < sizeof(e->label) - 1 ? label.size() : sizeof(e->label) - 1;
            memcpy(e->label, label.data(), n);
            e->label[n] = '\0';
        }
        out->controllers = ecosystems(table);
        out->paired = table.FabricCount() > 0;
    }
    // 11 digits shown as 4-3-4.
    if (strlen(manual) == 11) {
        snprintf(out->code, sizeof(out->code), "%.4s-%.3s-%.4s", manual, manual + 4, manual + 7);
    } else {
        strlcpy(out->code, manual, sizeof(out->code));
    }
    strlcpy(out->setup_uri, qr, sizeof(out->setup_uri));
    out->factory = false;
    return ESP_OK;
}

// As a controller's RemoveFabric does, for one fabric or every fabric; the
// last one's removal opens pairing (on_event).
static esp_err_t mt_unpair(int id, int *removed, bool *restarts)
{
    *removed = 0;
    *restarts = false;
    if (!s_started) {
        return ESP_ERR_INVALID_STATE;
    }
    lock::ScopedChipStackLock lock(portMAX_DELAY);
    chip::Server &server = chip::Server::GetInstance();
    chip::FabricTable &table = server.GetFabricTable();
    chip::FabricIndex idx[CHIP_CONFIG_MAX_FABRICS];
    int n = 0;
    for (const chip::FabricInfo &f : table) {
        if (n < CHIP_CONFIG_MAX_FABRICS && (id < 0 || f.GetFabricIndex() == id)) {
            idx[n++] = f.GetFabricIndex();
        }
    }
    if (id >= 0 && !n) {
        return ESP_ERR_NOT_FOUND;
    }
    esp_err_t res = ESP_OK;
    for (int i = 0; i < n; i++) {
        CHIP_ERROR e = table.Delete(idx[i]);
        if (e != CHIP_NO_ERROR) {
            ESP_LOGW(TAG, "Fabric %u could not be removed: %" CHIP_ERROR_FORMAT, idx[i], e.Format());
            res = ESP_FAIL;
            continue;
        }
        server.GetSecureSessionManager().ExpireAllSessionsForFabric(idx[i]);
        (*removed)++;
    }
    ESP_LOGW(TAG, "Removed %d of %d fabrics from the settings page; %u left", *removed, n, table.FabricCount());
    return res;
}

static const kb_platform_t s_platform = {
    .id = "matter",
    .start = mt_start,
    .pairing = mt_pairing,
    .controllers = mt_controllers,
    .unpair = mt_unpair,
    .mem_base = 0,
    .mem_per_unit = 0,
    .kinds = MT_KINDS,
    // Only the outdoor temperature so far, as a sensor of its own; off until
    // the person turns it on, so an update adds nothing to a home.
    .parts = KB_SHOW_OUTDOOR,
    .parts_opt_in = KB_SHOW_OUTDOOR,
    .parts_max = MT_PARTS_MAX,
};

extern "C" const kb_platform_t *kb_matter_platform(void)
{
    return &s_platform;
}
