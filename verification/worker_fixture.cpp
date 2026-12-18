// Test-only loopback transport. Return connection and worker identities to
// the disposable driver without exposing either on the station API.
#include "line_server.h"
#include "gale_key.h"
#include <iostream>
#include <sstream>
#include <stdexcept>

int main(int argc, char** argv) {
    if (argc != 2) return 2;
    pna::LineServer server([](const std::string& line) {
        if (line == "throw") throw std::runtime_error("fixture");
        if (line == "large") return std::string(8*1024*1024, 'x');
        std::ostringstream out;
        out << pna::KeyConnection::current() << ' ' << std::this_thread::get_id() << ' ' << line;
        return out.str();
    }, std::stoi(argv[1]));
    for (int i=0; i<2; ++i) {
        if (!server.start()) return 1;
        std::cout << "ready" << std::endl;
        std::string done;
        std::getline(std::cin, done);
        server.stop();
    }
}
