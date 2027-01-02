#pragma once
// One reading of the running processes: CPU used, age, parent, suspended or not.
// Comes from a single system call, so it also covers processes we may not open
// (an elevated service, for example).
#include <cstdint>
#include <string>
#include <vector>

namespace icmg::core {

struct ProcSample {
    unsigned long pid = 0;
    std::string   name;              // lower-case file name, "icmg.exe"
    uint64_t      created = 0;       // OS creation stamp; tells a reused pid apart
    double        cpu_s = 0;
    double        age_s = 0;
    bool          parent_alive = true;
    bool          suspended = false; // every thread is suspended
};

// Processes whose lower-case file name is in `names`. Empty outside Windows.
std::vector<ProcSample> sampleProcesses(const std::vector<std::string>& names);

// Terminate exactly the sampled process; false when it is gone, its pid now
// belongs to another process, or the OS refuses.
bool terminateSample(const ProcSample& p);

}  // namespace icmg::core
