#include <yaml-cpp/yaml.h>
#include <iostream>
#include <stdexcept>
#include <string>

// ---------- Báo lỗi kèm số dòng ----------
// Mark().line bắt đầu từ 0, nên phải +1 cho khớp với số dòng trong editor
[[noreturn]] void fail(const YAML::Node& n, const std::string& msg) {
    throw std::runtime_error("dòng " + std::to_string(n.Mark().line + 1) + ": " + msg);
}

int main() {
    YAML::Node root = YAML::LoadFile("tools/demo.yaml");
    YAML::Node cam  = root["cameras"][0];

    try { fail(cam["fps"], "fps sai kieu"); }
    catch (const std::exception& e) { std::cout << "1) " << e.what() << "\n"; }

    try { fail(cam, "camera loi"); }
    catch (const std::exception& e) { std::cout << "2) " << e.what() << "\n"; }

    try { fail(cam["khongco"], "thieu key"); }
    catch (const std::exception& e) { std::cout << "3) " << e.what() << "\n"; }

    return 0;
}