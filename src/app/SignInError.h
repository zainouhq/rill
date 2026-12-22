#pragma once
#include <QString>

namespace rill {

// Only locally authored messages reach setup. A proxy can echo credentials in
// its body, status text or redirect URL, even on an otherwise successful POST.
struct SignInError {
    QString message;
    bool serverField = false;
};

inline SignInError signInError(const QString& provider, int status, bool timedOut) {
    if (timedOut || status == 408 || status == 504)
        return {"Sign-in timed out. Check the connection and try again.", true};
    if (!status)
        return {"Could not connect. Check the server URL and your connection.", true};
    if (status == 401) {
        if (provider == "Miniflux") return {"Sign-in rejected. Check your Miniflux API key."};
        return {"Sign-in rejected. Check your FreshRSS username and API password."};
    }
    if (status == 403)
        return {"Access denied. Check API access and server permissions.", true};
    if (provider == "FreshRSS" && status == 400)
        return {"FreshRSS rejected the request. Check the username and server URL.", true};
    // FreshRSS also answers 503 while its API is switched off, which is its default.
    if (provider == "FreshRSS" && status == 503)
        return {"The FreshRSS API is unavailable. Enable API access in FreshRSS Settings → Authentication, or try again later.", true};
    if (status == 429)
        return {"Too many sign-in attempts. Wait a moment and try again."};
    if (status >= 500)
        return {provider + " is unavailable. Try again later.", true};
    if (status >= 300)
        return {provider + " API request failed (HTTP " + QString::number(status) + "). Check the server URL and API access.", true};
    if (provider == "FreshRSS")
        return {"No sign-in token received. Check the URL and enable the Google Reader API in FreshRSS.", true};
    return {"Unexpected Miniflux reply. Check the server URL and API access.", true};
}

}
