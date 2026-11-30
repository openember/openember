#include "fixtures.hpp"
#include "openember/sensor/one1000_uwb.hpp"
#include <array>
#include <chrono>
#include <cmath>
#include <fcntl.h>
#include <future>
#include <iostream>
#include <limits>
#include <poll.h>
#include <stdexcept>
#include <termios.h>
#include <thread>
#include <unistd.h>
namespace s = openember::sensor;
using namespace std::chrono_literals;
void Check(bool ok, const char *why) {
    if (!ok)
        throw std::runtime_error(why);
}
void Decoder() {
    const auto frame = fixtures::C5();
    auto heartbeat = fixtures::Hex("55 AA 00 05 00 59 03 FA 05 03 CD 97");
    s::One1000Decoder heartbeat_decoder;
    Check(heartbeat_decoder.Feed(heartbeat.data(), heartbeat.size(), 10).empty() &&
              heartbeat_decoder.Counters().heartbeats == 1,
          "heartbeat emitted target measurement");
    const auto check =
        s::One1000Decoder::Crc(reinterpret_cast<const std::uint8_t *>("123456789"), 9);
    Check(check == 0x31c3, "CRC polynomial wrong");
    for (std::size_t split = 0; split <= frame.size(); ++split) {
        s::One1000Decoder d;
        auto a = d.Feed(frame.data(), split, 10),
             b = d.Feed(frame.data() + split, frame.size() - split, 20);
        Check(a.size() + b.size() == 1, "fragmented C5 lost");
        const auto &f = a.empty() ? b.front() : a.front();
        const auto &m = f.sample;
        Check(f.device_time_ms == 0x8895 && f.has_sample_index && m.anchor_id.empty() &&
                  m.tag_id == "0",
              "C5 IDs/index conflated");
        Check(m.elevation_valid && m.range_valid && std::abs(m.range_m - .419620484) < 1e-6,
              "C5 data lost");
        Check(m.sample_time_monotonic_ns == 0 &&
                  m.receive_time_monotonic_ns == (a.empty() ? 20 : 10),
              "send clock promoted to acquisition clock");
    }
    auto c8 = fixtures::C8();
    s::One1000Decoder d;
    auto native = d.Feed(c8.data(), c8.size(), 1);
    Check(native.size() == 1 && native[0].sample.anchor_id == "457" &&
              !native[0].sample.position_xy_valid && native[0].position_state == 1,
          "unknown native state silently valid");
    c8[7 + 30] = 0;
    fixtures::FixCrc(c8);
    native = d.Feed(c8.data(), c8.size(), 2);
    Check(native[0].sample.position_xy_valid && !native[0].sample.position_z_valid &&
              !native[0].sample.elevation_valid &&
              std::abs(native[0].sample.position_m.y + .023146810) < 1e-6,
          "C8 native XY lost");
    auto normalized = s::ApplyUwbConvention(native[0].sample, {});
    Check(normalized.position_m.x == native[0].sample.position_m.x && !normalized.position_z_valid,
          "native XY recomputed using range");
    for (auto state : {254, 253, 99}) {
        c8[37] = state;
        fixtures::FixCrc(c8);
        native = d.Feed(c8.data(), c8.size(), 3);
        Check(!native[0].sample.position_xy_valid && !native[0].sample.range_valid,
              "invalid state accepted");
    }
    auto invalid = frame;
    invalid[10] ^= 1;
    invalid.insert(invalid.end(), frame.begin(), frame.end());
    auto recovered = d.Feed(invalid.data(), invalid.size(), 3);
    Check(recovered.size() == 1 && d.Counters().crc_errors, "CRC recovery failed");
    auto bad_pitch = frame;
    fixtures::Put32(bad_pitch, 29, 0xffffffff);
    fixtures::FixCrc(bad_pitch);
    auto partial = d.Feed(bad_pitch.data(), bad_pitch.size(), 4);
    Check(partial.size() == 1 && !partial[0].sample.elevation_valid &&
              !s::ApplyUwbConvention(partial[0].sample, {}).position_xy_valid,
          "missing elevation projected as planar range");
    auto malformed = frame;
    malformed.insert(malformed.end() - 2, 0xe7);
    malformed[3]++;
    fixtures::FixCrc(malformed);
    Check(d.Feed(malformed.data(), malformed.size(), 5).empty(),
          "partial results emitted from invalid TLV batch");
    std::vector<std::uint8_t> noise(100000, 0x55);
    noise.insert(noise.end(), frame.begin(), frame.end());
    Check(d.Feed(noise.data(), noise.size(), 6).size() == 1, "noise recovery failed");
    auto sample = s::ApplyUwbConvention(d.Feed(frame.data(), frame.size(), 6).front().sample, {});
    const auto native_e = sample.elevation_rad;
    s::UwbConvention convention;
    convention.elevation_sign = -1;
    convention.azimuth_sign = -1;
    convention.azimuth_offset_deg = 90;
    const auto changed = s::ApplyUwbConvention(sample, convention);
    Check(changed.elevation_rad == -native_e && changed.position_m.z < 0,
          "elevation sign conversion wrong");
}
struct Pty {
    int master = -1;
    std::string path;
    Pty() {
        master = posix_openpt(O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
        Check(master >= 0, "PTY open failed");
        Check(grantpt(master) == 0 && unlockpt(master) == 0, "PTY setup failed");
        path = ptsname(master);
    }
    ~Pty() {
        if (master >= 0)
            close(master);
    }
    void Send(const std::vector<std::uint8_t> &bytes) {
        Check(write(master, bytes.data(), bytes.size()) == static_cast<ssize_t>(bytes.size()),
              "PTY write failed");
    }
};
void Driver() {
    Pty p;
    const int guard = open(p.path.c_str(), O_RDONLY | O_NOCTTY | O_NONBLOCK);
    Check(guard >= 0, "test slave open failed");
    termios before{};
    Check(tcgetattr(guard, &before) == 0, "get initial termios failed");
    s::UwbDriverConfig config;
    config.driver = "one1000";
    config.protocol = "one1000-v3";
    config.model = "ONE1000";
    config.device = p.path;
    s::One1000Uwb driver(config);
    Check(driver.Start().Ok(), "driver start failed");
    s::One1000Uwb duplicate(config);
    Check(!duplicate.Start().Ok(), "second serial owner allowed");
    pollfd no_tx{p.master, POLLIN, 0};
    Check(poll(&no_tx, 1, 5) == 0, "driver wrote a device command");
    p.Send(fixtures::C5());
    auto value = driver.ReadSample(100ms);
    Check(value.Ok() && value.Value().sequence == 1 &&
              value.Value().receive_time_monotonic_ns > 0 &&
              value.Value().sample_time_monotonic_ns == 0 && !value.Value().clock_domain.empty(),
          "serial sample identity/time wrong");
    const auto first = value.Value();
    p.Send(fixtures::C5());
    Check(!driver.ReadSample(25ms).Ok(), "duplicate measurement replayed");
    driver.Stop();
    termios restored{};
    Check(tcgetattr(guard, &restored) == 0 && restored.c_cflag == before.c_cflag &&
              restored.c_lflag == before.c_lflag && cfgetospeed(&restored) == cfgetospeed(&before),
          "host UART settings not restored");
    Check(driver.Start().Ok(), "driver restart failed");
    p.Send(fixtures::C5At(0xfffffff0));
    value = driver.ReadSample(100ms);
    Check(value.Ok() && value.Value().clock_domain != first.clock_domain,
          "restart retained old clock session");
    p.Send(fixtures::C5At(16));
    Check(driver.ReadSample(100ms).Ok(), "device timestamp wrap rejected");
    p.Send(fixtures::C5At(15));
    Check(!driver.ReadSample(20ms).Ok(), "backward time accepted");
    p.Send(fixtures::C5At(16, 1));
    Check(driver.ReadSample(100ms).Ok(), "new index at same device time rejected");
    auto future = std::async(std::launch::async, [&] { return driver.ReadSample(5s); });
    std::this_thread::sleep_for(15ms);
    const auto began = std::chrono::steady_clock::now();
    driver.Stop();
    Check(future.wait_for(200ms) == std::future_status::ready && !future.get().Ok() &&
              std::chrono::steady_clock::now() - began < 200ms,
          "Stop failed to cancel read");
    Check(driver.Start().Ok(), "restart after cancel failed");
    close(p.master);
    p.master = -1;
    auto disconnected = driver.ReadSample(100ms);
    Check(!disconnected.Ok() &&
              disconnected.Err().code == openember::hardware::ErrorCode::kDisconnected,
          "disconnect not reported");
    driver.Stop();
    close(guard);
}
int main(int argc, char **argv) {
    try {
        Check(argc == 2, "test case required");
        if (std::string(argv[1]) == "decoder")
            Decoder();
        else
            Driver();
        return 0;
    } catch (const std::exception &e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
