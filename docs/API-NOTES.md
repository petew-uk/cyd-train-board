# API notes: OpenLDBWS, Darwin, Rail Data Marketplace and Huxley 2

## What this project uses today
National Rail's **OpenLDBWS** (Live Departure Boards Web Service), a SOAP service:

`https://lite.realtime.nationalrail.co.uk/OpenLDBWS/ldb9.asmx`

Calls used: `GetDepartureBoard`, `GetArrivalBoard`, `GetServiceDetails` (calling points). The token goes in the SOAP header. The sketch uses a 120-minute time window (60 min for the "next hour" mode), so a board shows up to about 2 hours ahead. OpenLDBWS is the public window onto National Rail's **Darwin** real-time data.

## Deprecation
The legacy OpenLDBWS registration route is being superseded by the **Rail Data Marketplace (RDM)**, where new keys are issued. I have not found an official retirement date for the old endpoint, so check National Rail's current announcements before relying on it. Details of RDM endpoints, authentication and rate limits should be confirmed on the RDM site rather than taken from this document (some users have reported rate-limit "429" errors on RDM).

## Adapting to Darwin via Huxley 2
[Huxley 2](https://github.com/jpsingleton/Huxley2) is a community JSON/REST proxy that sits in front of the LDBWS SOAP API and exposes simple URLs such as `/departures/PRE/10`. You can run it yourself (Docker/.NET) with your own token, or use a public instance, which has no uptime guarantee.

To adapt this project:
1. Run Huxley 2 on a home server (or other host) with your token configured.
2. Replace the SOAP request in `fetchBoard()` / the service-details fetch with an HTTP GET to your Huxley URL (JSON, with `expand=true` to include calling points).
3. Replace `parser.h` (the SOAP/XML streaming parser) with a JSON parse (ArduinoJson) that fills the same `Service` structure.
4. The display, web page and settings code need no change.

Notes: Huxley 2 proxies LDBWS, so it inherits whatever upstream changes happen; its repository was reported archived in 2026 and I have not confirmed whether it works with RDM credentials. Verify before depending on it. If you build a direct RDM version, the same steps 2–3 apply.
