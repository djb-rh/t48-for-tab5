// The browser file manager for /burner, served by the app over the launcher's NET sockets (web_papp.cpp).
#pragma once

#include <string>

namespace burner {
namespace webserv {

void begin();    // starts the server thread; it waits for Wi-Fi by itself
void end();      // stops it (before the app returns)
int port();      // 80 or 8080 once listening, 0 before
bool takeChosenImage(std::string *path);   // an image the browser asked to make current

}  // namespace webserv
}  // namespace burner
