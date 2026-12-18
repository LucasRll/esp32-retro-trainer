#pragma once
#include <Arduino.h>

// Direct upload of recorded rides to Strava (official API, OAuth 2).
//
// Setup (once): create an API application on strava.com/settings/api,
// enter its Client ID / Client Secret in the web app, then "connect" - the
// browser goes to Strava, the user approves "activity:write", Strava
// redirects back to http://<trainer>/strava/callback and the ESP32 swaps
// the code for tokens. The refresh token is stored in NVS.
//
// Upload: the ESP32 converts the ride to FIT (sport_type VirtualRide) and
// uploads it over HTTPS in a background task, so BLE and the ride loop keep
// running. Network errors are retried later; results are stored next to the
// ride as /rides/<id>.st ({"s":"ok"|"dup"|"err", ...}).
namespace strava {

void begin();

// Called when a ride recording has been saved (auto upload if enabled).
void onRideSaved(const String& rideId, uint32_t startUnix);

void requestUpload(const String& rideId);
void requestExchange(const String& code);
bool setConfig(const String& clientId, const String& clientSecret, bool autoUpload);
void disconnect();

String statusJson();
String rideStatusJson(const String& rideId);  // contents of the .st file or ""

}  // namespace strava
