# kb_usage

Anonymous usage statistics: the choice made on the settings page, the random number that exists only while sharing is on, and one small report a day to the project's relay. An answer counts for the question it was given to: when a report comes to tell more, everybody is asked again. What a report holds and when one is due is in `kb_usage_report.c`, without ESP-IDF headers, tested on the host.

Depends on: `kb_core`, `kb_net`, `kb_settings`, `kb_ota`, `kb_mqtt`.

Spec: [usage-statistics.md](../../docs/usage-statistics.md)
