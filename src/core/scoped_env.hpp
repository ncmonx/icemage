#pragma once
// Set an environment variable for the lifetime of the object, then restore the
// caller's value. Process-wide, so not for use while other threads read env.
#include <cstdlib>
#include <string>

namespace icmg::core {

class ScopedEnv {
public:
    ScopedEnv(const std::string& name, const std::string& value) : name_(name) {
        if (const char* p = std::getenv(name.c_str())) { prev_ = p; had_ = true; }
        set(value);
    }
    ~ScopedEnv() { set(had_ ? prev_ : std::string()); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    void set(const std::string& v) const {
#ifdef _WIN32
        _putenv_s(name_.c_str(), v.c_str());   // empty value = unset
#else
        if (v.empty()) unsetenv(name_.c_str());
        else           setenv(name_.c_str(), v.c_str(), 1);
#endif
    }
    std::string name_, prev_;
    bool        had_ = false;
};

}  // namespace icmg::core
