/* The one request of the launcher's update check (update.h): a HEAD request over HTTPS whose redirect
 * is read, not followed. It sends nothing of the user's: no cookie, no identifier, only the program's
 * name and version in the User-Agent.
 *
 * Windows sends it through WinHTTP. Linux, the Steam Deck and macOS load the system's libcurl when the
 * first check runs; without it the check says so and the launcher goes on. */
#ifndef ZOHAR_APP_UPDATE_HTTP_H
#define ZOHAR_APP_UPDATE_HTTP_H

#include <string>

/* Asks url (https:// only) with HEAD and gives the address its redirect leads to in location. Returns
 * the HTTP status (302 for a redirect), or 0 when no answer came, with the reason in why. */
int update_http_redirect(const std::string &url, const std::string &user_agent, std::string *location,
                         std::string *why);

#endif
