# kb_web

HTTP server on port 80: serves the embedded gzipped UI (built from `web/`), the JSON API, and the WebSocket for live updates. Handles admin password creation, login sessions and the setup-mode-only endpoints.

Depends on: all other components.

Spec: [http-api.md](../../docs/http-api.md), [web-ui.md](../../docs/web-ui.md)
