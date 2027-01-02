// SPDX-License-Identifier: GPL-3.0-or-later
//
// Build options for KazeBridge32, Tasmota style.
//
// This file holds every option with the value of the official images.
// Don't edit it for your own build: create config/user_config_override.h
// (git ignores it; start from user_config_override_sample.h) and change
// only what you need there, each option with #undef first:
//
//   #undef  KB_INT_HITACHI
//   #define KB_INT_HITACHI 0
//
// The build reads both files with tools/kb_config.py (it doesn't compile
// them), so they may contain only #define and #undef lines and comments.
// Values are numbers (0 = off, 1 = on) or "strings"; long strings can be
// split into several "parts" "like this". `python3 tools/kb_config.py show`
// prints what a build will use. A changed option takes effect at the next
// build, also in an existing build directory.
//
// Options marked "first boot" only seed the settings of a bridge that has
// none yet (after flashing with erase); they never change saved settings,
// which are edited on the bridge's own pages. Presets put their passwords
// into the image and the build directory: don't share such an image.
//
// The boot log names the options a build changed (never their values).

// ---- Brands ---------------------------------------------------------------
// 1 builds an integration in, 0 leaves it out to save flash. At least one
// must stay on. An image without a brand keeps that brand's devices stored
// on the bridge, shown as "not supported by this version", until an image
// with it runs again.

#define KB_INT_DAIKIN 1          // Daikin adapters on the local network
#define KB_INT_ONECTA 1          // Daikin adapters on the cloud of the Onecta app: Onecta account
#define KB_INT_SKYPORTHOME 1     // Daikin mini splits (US) on the cloud of the SkyportHome app: SkyportHome account
#define KB_INT_PANASONIC 1       // Panasonic (Taiwan): Smart App account and the local CZ-T006/T007 module
#define KB_INT_COMFORTCLOUD 1    // Panasonic (outside Taiwan): Comfort Cloud account
#define KB_INT_HITACHI 1         // Hitachi (Taiwan): cloud account
#define KB_INT_AIRCLOUD 1        // Hitachi (outside Taiwan): airCloud Go account, Japan's Shirokuma-kun app included
#define KB_INT_EXOSITE 1         // Exosite cloud account (HOTAI Smart Home)
#define KB_INT_MHI 1             // Mitsubishi Heavy Industries: the local WF-RAC adapter (Smart M-Air)
#define KB_INT_ECHONET 1         // ECHONET Lite: air conditioners sold in Japan, on the local network
#define KB_INT_AIRZONE 1         // Airzone: Aidoo Pro on any make of air conditioner, and zone systems, on the local network
#define KB_INT_AIRMON 1          // Mitsubishi Heavy Industries (Taiwan): AIRMON cloud account
#define KB_INT_DYSON 1           // Dyson fans, purifiers and Hot+Cool heaters (account once, then local)
#define KB_INT_MIHOME 1          // Xiaomi Home account: air conditioners, heaters, dehumidifiers, fans, purifiers; local where they allow it
#define KB_INT_MELECTW 1         // Mitsubishi Electric (Taiwan): cloud account of Mitsubishi Electric Taiwan's app
#define KB_INT_MELEC 1           // Mitsubishi Electric: the local Wi-Fi interface (MAC-5x7, MAC-5x8) and MELCloud Home
#define KB_INT_KUMO 1            // Mitsubishi Electric (US, Canada): Comfort or kumo cloud account, local where it allows

// ---- Smart home platforms -------------------------------------------------
// HomeKit is always built in. Matter needs 8 MB of flash; 0 leaves it out
// of an 8 MB build too (4 MB builds never have it).

#define KB_MATTER 1

// ---- Web UI languages -----------------------------------------------------
// "" builds in every language of i18n/languages.json. Otherwise list the
// codes from that file, separated by spaces, to make the page smaller:
// each language adds about 6.5 KB to the flash (the brands and Matter
// above weigh far more). The page starts in the browser's language when
// it is built in and falls back to the default: KB_UI_DEFAULT_LANGUAGE,
// or "" for the registry's default when it is built in, else the first
// one listed. With one language the language button is hidden.

#define KB_UI_LANGUAGES ""
#define KB_UI_DEFAULT_LANGUAGE ""

// ---- Firmware updates -----------------------------------------------------
// Where "Check for Updates" looks. The answer must be a release in the
// shape of GitHub's API: only tag_name, body, assets[].name and
// assets[].browser_download_url are read. So the release.json each
// official release carries works (a fork changes the owner/repo part), as
// do a GitHub or Gitea/Forgejo API release URL and a static JSON file on
// any web server. The bridge installs the asset named
// kazebridge32-<version>-<build>.bin, only when it is newer than the
// running version.
//
// In a build with an address of your own, Official Versions Only on the
// bridge's Firmware page starts off, so the bridge installs your images
// whether they are signed or not. Then only https:// vouches for them: a
// URL starting with http:// is allowed (and then http:// images too), but
// nothing checks where those come from. With https:// every download must
// be https.

#define KB_OTA_URL "https://kazebridge32.ctsite.cc/firmware/release.json"

// The Beta channel: a second address of the same shape. When set, the
// Firmware page offers a choice between Stable (KB_OTA_URL) and Beta;
// "" offers Stable only. Beta releases must still be newer than the
// running version, so going back to Stable offers nothing until Stable
// passes the installed beta. Official images read the site's beta.json
// from 0.5.0-beta.1 on, so like KB_OTA_URL it must keep being served.
#define KB_OTA_BETA_URL "https://kazebridge32.ctsite.cc/firmware/beta.json"

// Daikin Onecta signs in with the identifiers of Daikin's own app. When
// Daikin no longer takes the ones in this firmware, the bridge reads newer
// ones from this address, at most once an hour and only then. The site
// serves components/kb_int_onecta/onecta-app.json here. "" never looks.
// Official images read it from 1.0.2-beta.4 on, so it must keep being
// served.
#define KB_ONECTA_APP_URL "https://kazebridge32.ctsite.cc/firmware/onecta-app.json"

// A server with a self-signed certificate: the CA certificate (PEM) that
// signed it, or the server's own self-signed certificate, as a file name
// in config/ (or an absolute path). It is used only for the hosts of
// KB_OTA_URL and KB_OTA_BETA_URL; other hosts, such as a redirect
// elsewhere, are checked against the usual public certificate
// authorities, as with "".
#define KB_OTA_CA_FILE ""

// The <build> part of the asset name; "" means the chip (esp32, esp32s3,
// esp32c6), or esp32-4mb for the 4 MB build.
#define KB_OTA_BUILD ""

// The name reported to the web installer, which offers an update without
// erase only when it matches its manifest. "" keeps the build's own.
#define KB_FIRMWARE_NAME ""

// A private key to sign this build's images with, as an absolute path or a
// file in config/: ECDSA P-256 for the classic ESP32, RSA-3072 for the
// ESP32-S3 and ESP32-C6 (the build checks it). "" uses the chip's key in
// keys/ when there is one; without a key the images are unsigned, which is
// all a custom build needs. Bridges take the project's signature and no
// other for an official version (the public keys in config/certs/), so your
// own images need Official Versions Only off whether they are signed or not.
#define KB_SIGNING_KEY ""

// ---- Usage statistics -------------------------------------------------------
// Where a bridge posts its small daily report once the person at its
// settings page chose Share: the project's relay, which passes the numbers
// on to Google Analytics (docs/usage-statistics.md, relay/usage/). Nothing
// is sent before that choice. Your own build asks too, and its reports say
// that it is not an official one. Change this to the address of your own
// copy of the relay, or to "" to leave the feature out; whoever publishes
// builds for other people should do one of the two.

#define KB_USAGE_URL "https://kazebridge32.ctsite.cc/usage/v1"

// ---- MQTT -------------------------------------------------------------------
// A broker with a self-signed certificate: its CA certificate (PEM), as a
// file in config/ or an absolute path. With it, only brokers whose
// certificate that CA signed are accepted, and the certificate must name
// the broker the way the bridge is given it (host name or address). ""
// checks the broker against the usual public certificate authorities when
// "Use TLS" is on.

#define KB_MQTT_CA_FILE ""

// ---- First-boot presets -----------------------------------------------------
// Wi-Fi: with an SSID, a new bridge joins this network right away, and
// setup continues at http://kazebridge32-xxxx.local on that network. The
// setup hotspot still comes up at once, so a preset that doesn't join can
// be corrected from a phone.

#define KB_WIFI_SSID ""
#define KB_WIFI_PASSWORD ""

// MQTT: with a host, a new bridge starts with MQTT on and these settings.
// Port 0 means 1883, or 8883 with TLS.

#define KB_MQTT_HOST ""
#define KB_MQTT_PORT 0
#define KB_MQTT_TLS 0
#define KB_MQTT_USER ""
#define KB_MQTT_PASSWORD ""
#define KB_MQTT_PREFIX ""        // device topic <prefix>_<bridge ID>; "" means kaze

// ---- Setup hotspot ------------------------------------------------------------
// "" leaves the KazeBridge32-XXXX hotspot open. 8 to 63 characters protect
// it with WPA2; put the password on the bridge's label.

#define KB_HOTSPOT_PASSWORD ""

// ---- Hardware and limits ------------------------------------------------------

#define KB_MAX_UNITS 0           // devices per bridge; 0: 8 on a classic ESP32 without PSRAM, 12 with it, 24 on other chips
#define KB_TLS_SLOTS 0           // TLS sessions open at once; 0: 2 without PSRAM, 4 with it
#define KB_BUTTON_GPIO -1        // the reset button; -1: the board's boot button (GPIO 0, or 9 on the ESP32-C6)
