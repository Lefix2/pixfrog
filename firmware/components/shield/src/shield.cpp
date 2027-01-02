#include "shield.h"

#include <atomic>
#include <cstdio>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "dmx_manager.h"
#include "led_output.h"
#include "ribbit_link.h"
#include "sim_line.h"

namespace pixfrog::shield {

namespace {

constexpr const char* TAG       = "SHIELD";
constexpr int kI2cTimeoutMs     = 50;
constexpr uint32_t kI2cHz       = 400'000;
constexpr uint32_t kTickMs      = 50;    // a change of protocol is applied within
constexpr uint32_t kRefreshMs   = 1000;  // the modes are written again, changed or not
constexpr uint32_t kRelayMs     = 5;     // the photo relay of an output takes 2
constexpr uint32_t kHoldMs      = 1000;  // the frame in flight, at the lowest rate
constexpr uint32_t kOutputsStop = 5;

Pins g_pins{};
i2c_master_dev_handle_t g_modes = nullptr;
bool g_running                  = false;

// The jobs: asked for by any task, done by ours, one at a time, read by all.
portMUX_TYPE g_mux = portMUX_INITIALIZER_UNLOCKED;
Search g_search{};
Job g_job{};                         // of whoever set g_search to Running
std::atomic<uint32_t> g_asked{ 0 };  // 1 = g_job is there to be done

i2c_device_config_t device_at(uint8_t address) {
    i2c_device_config_t d{};
    d.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    d.device_address  = address;
    d.scl_speed_hz    = kI2cHz;
    return d;
}

bool write_modes(const Modes& m) {
    const uint8_t levels[3]    = { kRegOutput, m.rs485, m.txen1 };
    const uint8_t direction[3] = { kRegDirection, 0, 0 };
    return i2c_master_transmit(g_modes, levels, sizeof(levels), kI2cTimeoutMs) == ESP_OK &&
           i2c_master_transmit(g_modes, direction, sizeof(direction), kI2cTimeoutMs) == ESP_OK;
}

Modes wanted() {
    led::Protocol p[config::kNumChannels];
    for (size_t i = 0; i < config::kNumChannels; ++i)
        p[i] = config::get_channel(i).protocol;
    return modes_for(p, config::kNumChannels);
}

// Keeps the expander as the config says. Written again now and then: one that
// lost its supply for a moment comes back as eight strips.
void keep_modes(uint32_t elapsed_ms) {
    static Modes shown{};
    static uint32_t left_ms = 0;
    static bool failing     = false;
    const Modes m           = wanted();
    left_ms                 = left_ms > elapsed_ms ? left_ms - elapsed_ms : 0;
    if (left_ms && m.rs485 == shown.rs485 && m.txen1 == shown.txen1) return;
    const bool ok = write_modes(m);
    if (!ok && !failing) ESP_LOGE(TAG, "the mode of the outputs cannot be written");
    failing = !ok;
    shown   = m;
    left_ms = ok ? kRefreshMs : kTickMs;
}

void progress(size_t cards) {
    portENTER_CRITICAL(&g_mux);
    g_search.cards = static_cast<uint8_t>(cards);
    portEXIT_CRITICAL(&g_mux);
}

void finish(const Search& s) {
    portENTER_CRITICAL(&g_mux);
    g_search = s;
    portEXIT_CRITICAL(&g_mux);
    char text[96];
    describe(s, text, sizeof(text));
    ESP_LOGI(TAG, "output %u: %s", static_cast<unsigned>(s.output + 1), text);
}

void wait(uint32_t ms) {
    vTaskDelay(pdMS_TO_TICKS(ms));
}

bool wait_held() {
    for (uint32_t ms = 0; ms < kHoldMs; ms += kOutputsStop) {
        if (output::held()) return true;
        wait(kOutputsStop);
    }
    return output::held();
}

Search failed(const Job& job, const char* why) {
    Search s{};
    s.step   = Step::Failed;
    s.output = job.output;
    s.why    = why;
    return s;
}

// On the pair of the output, once the bus has let go of it.
Search run_on_line(const Job& job) {
    if (config::shield_simulated()) {
        // The images of a line whose cards are known keep its supplies on.
        if (config::get_line(job.output).count) sim_power(job.output) = sim_cards(job.output).count;
        SimLine line(job.output, wait, progress);
        return run(job, line);
    }
    wait(kRelayMs);
    UartLink link;
    if (!link.open(g_pins.bus_gpio_16[job.output * 2], g_pins.transmit_gpio, progress))
        return failed(job, "no serial port");
    const Search s = run(job, link);
    link.close();
    return s;
}

void do_job(const Job& job) {
    if (g_modes) keep_modes(kRefreshMs);
    output::hold(true);
    const Search s = wait_held() ? run_on_line(job) : failed(job, "the outputs did not stop");
    output::hold(false);
    finish(s);
}

const char* ask_for(const Job& job) {
    if (const char* why = refuse(job)) return why;
    if (!g_running) return "the shield did not start";
    portENTER_CRITICAL(&g_mux);
    const bool busy = g_search.step == Step::Running;
    if (!busy) {
        g_search         = Search{};
        g_search.step    = Step::Running;
        g_search.output  = job.output;
        g_search.setting = job.kind != Job::Detect;
    }
    portEXIT_CRITICAL(&g_mux);
    if (busy) return "a line is being asked already";
    g_job = job;  // ours alone until the search is over
    g_asked.store(1, std::memory_order_release);
    return nullptr;
}

void task(void*) {
    while (true) {
        if (g_modes) keep_modes(kTickMs);
        if (g_asked.exchange(0, std::memory_order_acq_rel)) do_job(g_job);
        wait(kTickMs);
    }
}

// One look at the bus: what the expander says, or why it says nothing.
esp_err_t read_version(i2c_master_bus_handle_t bus, uint8_t& port0) {
    const esp_err_t there = i2c_master_probe(bus, kAuxAddress, kI2cTimeoutMs);
    if (there != ESP_OK) return there;
    const i2c_device_config_t cfg = device_at(kAuxAddress);
    i2c_master_dev_handle_t dev   = nullptr;
    esp_err_t err                 = i2c_master_bus_add_device(bus, &cfg, &dev);
    if (err != ESP_OK) return err;
    const uint8_t reg = kRegInput;
    err               = i2c_master_transmit_receive(dev, &reg, 1, &port0, 1, kI2cTimeoutMs);
    i2c_master_bus_rm_device(dev);
    return err;
}

}  // namespace

config::Shield look(int i2c_port, int sda_gpio, int scl_gpio) {
#ifdef CONFIG_PIXFROG_SHIELD_V2_SIMULATED
    ESP_LOGW(TAG, "bench build: a V2 is simulated, and so are its cards");
    return config::Shield::Simulated;
#endif
    i2c_master_bus_config_t cfg{};
    cfg.clk_source                   = I2C_CLK_SRC_DEFAULT;
    cfg.i2c_port                     = i2c_port;
    cfg.sda_io_num                   = static_cast<gpio_num_t>(sda_gpio);
    cfg.scl_io_num                   = static_cast<gpio_num_t>(scl_gpio);
    cfg.glitch_ignore_cnt            = 7;
    cfg.flags.enable_internal_pullup = 1;
    i2c_master_bus_handle_t bus      = nullptr;
    if (i2c_new_master_bus(&cfg, &bus) != ESP_OK) return config::Shield::Unknown;

    // Nobody at this address three times over is a V1. A bus that does not work
    // says nothing: another device may hold it.
    config::Shield seen = config::Shield::Unknown;
    for (int tries = 0; tries < 3; ++tries) {
        uint8_t port0       = 0;
        const esp_err_t err = read_version(bus, port0);
        if (err == ESP_OK) {
            seen = is_v2(port0) ? config::Shield::V2 : config::Shield::V1;
            if (seen != config::Shield::V2)
                ESP_LOGW(TAG, "unknown version %u on the shield: taken for a V1", port0 >> 4);
            break;
        }
        if (err == ESP_ERR_NOT_FOUND)
            seen = config::Shield::V1;
        else
            i2c_master_bus_reset(bus);
        vTaskDelay(pdMS_TO_TICKS(2));
    }
    i2c_del_master_bus(bus);
    ESP_LOGI(TAG, "%s",
             seen == config::Shield::V2   ? "V2"
             : seen == config::Shield::V1 ? "V1"
                                          : "cannot be read");
    return seen;
}

bool start(const Pins& pins) {
    if (!config::shield_v2()) return false;
    g_pins = pins;
    if (config::shield_v2_wired()) {
        const i2c_device_config_t cfg = device_at(kModesAddress);
        if (!pins.i2c_bus || i2c_master_bus_add_device(pins.i2c_bus, &cfg, &g_modes) != ESP_OK) {
            ESP_LOGE(TAG, "no I2C bus: the outputs stay as strips without a clock");
            return false;
        }
        keep_modes(kRefreshMs);  // before the first frame
    }
    g_running = xTaskCreatePinnedToCore(task, "shield", 4096, nullptr, 4, nullptr, 0) == pdPASS;
    return g_running;
}

const char* detect(size_t output) {
    return ask_for({ Job::Detect, static_cast<uint8_t>(output < 255 ? output : 255), 0 });
}

const char* write_bars(size_t output, const config::ChannelConfig& c) {
    if (!led::is_line(c.protocol)) return nullptr;
    const Job job = white_job(output, c);
    // While they are being written, what the bars do now is not what they will:
    // asked for all the same, so that the caller hears that it is not taken.
    const Search now   = last_search();
    const bool writing = now.step == Step::Running && now.setting && now.output == output;
    return writing || has_work(job) ? ask_for(job) : nullptr;
}

Search last_search() {
    portENTER_CRITICAL(&g_mux);
    const Search s = g_search;
    portEXIT_CRITICAL(&g_mux);
    return s;
}

}  // namespace pixfrog::shield
