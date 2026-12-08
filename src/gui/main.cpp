#define _POSIX_C_SOURCE 200809L

#include "memscope/shared_report.h"
#include "memscope/platform.h"

#include <GL/gl.h>
#include <GLFW/glfw3.h>
#include <imgui.h>
#include <implot.h>

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cmath>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <sstream>
#include <string>
#include <vector>

#include <fcntl.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/mman.h>
#if defined(__APPLE__)
#include <libproc.h>
#else
#include <dirent.h>
#include <sys/prctl.h>
#endif
#include <sys/wait.h>
#include <unistd.h>

extern char **environ;

namespace {

struct Monitor {
    SharedReport *report = nullptr;
    int shm_fd = -1;
    std::string shm_name;
    pid_t target_pid = -1;
    bool running = false;
    bool stop_requested = false;
    bool has_exit_code = false;
    int exit_code = 0;
    std::string error;
    TrackerStats stats{};
    double started_at = 0.0;
    double last_sample = 0.0;
    std::vector<double> sample_times;
    std::vector<double> sample_bytes;
    std::vector<double> sample_allocations;
    size_t descendant_count = 0;
    uint64_t resident_bytes = 0;
    std::string target_command;
};

double pending_scroll = 0.0;
volatile std::sig_atomic_t shutdown_requested = 0;
volatile std::sig_atomic_t guardian_signal = 0;

void handle_shutdown_signal(int) {
    shutdown_requested = 1;
}

void handle_guardian_signal(int signal_number) {
    guardian_signal = signal_number;
}

int run_guardian(int argc, char **argv) {
    if (argc < 2 || std::strcmp(argv[1], "--memscope-guardian") != 0) {
        return -1;
    }
    if (argc < 4) {
        return 126;
    }

    char *parent_end = nullptr;
    long expected_parent = std::strtol(argv[2], &parent_end, 10);
    const char *preload = std::getenv("MEMSCOPE_GUARDIAN_PRELOAD");
    const char *shared_memory = std::getenv("MEMSCOPE_GUARDIAN_SHM_NAME");
    if (parent_end == argv[2] || *parent_end != '\0' || expected_parent <= 0 ||
        preload == nullptr || shared_memory == nullptr || getppid() != expected_parent) {
        return 126;
    }

    struct sigaction action{};
    action.sa_handler = handle_guardian_signal;
    sigemptyset(&action.sa_mask);
    if (sigaction(SIGTERM, &action, nullptr) != 0 ||
        sigaction(SIGUSR1, &action, nullptr) != 0) {
        return 126;
    }

#if !defined(__APPLE__)
    if (prctl(PR_SET_PDEATHSIG, SIGUSR1) != 0 || getppid() != expected_parent) {
        return 126;
    }
#endif
    if (guardian_signal == SIGUSR1) {
        return 128 + SIGUSR1;
    }

    pid_t child_pid = fork();
    if (child_pid < 0) {
        return 126;
    }
    if (child_pid == 0) {
        if (setpgid(0, getppid()) != 0 ||
            setenv(MEMSCOPE_PRELOAD_ENV, preload, 1) != 0 ||
            setenv("MEMSCOPE_SHM_NAME", shared_memory, 1) != 0) {
            _exit(126);
        }
        unsetenv("MEMSCOPE_GUARDIAN_PRELOAD");
        unsetenv("MEMSCOPE_GUARDIAN_SHM_NAME");
        execvp(argv[3], &argv[3]);
        _exit(errno == ENOENT || errno == ENOTDIR ? 127 : 126);
    }

    setpgid(child_pid, getpid());
    int status = 0;
    bool termination_forwarded = false;
    for (;;) {
#if defined(__APPLE__)
        if (getppid() != expected_parent) {
            kill(-getpgrp(), SIGKILL);
            return 128 + SIGKILL;
        }
#endif
        if (guardian_signal == SIGUSR1) {
            kill(-getpgrp(), SIGKILL);
            return 128 + SIGKILL;
        }
        if (guardian_signal == SIGTERM && !termination_forwarded) {
            kill(child_pid, SIGTERM);
            termination_forwarded = true;
        }

        pid_t result = waitpid(child_pid, &status, WNOHANG);
        if (result == child_pid) {
            if (WIFEXITED(status)) {
                return WEXITSTATUS(status);
            }
            if (WIFSIGNALED(status)) {
                return 128 + WTERMSIG(status);
            }
            return 1;
        }
        if (result < 0 && errno != EINTR) {
            return 1;
        }
        usleep(10000);
    }
}

struct KeyMap {
    ImGuiKey imgui_key;
    int glfw_key;
};

constexpr KeyMap key_map[] = {
    {ImGuiKey_Tab, GLFW_KEY_TAB},
    {ImGuiKey_LeftArrow, GLFW_KEY_LEFT},
    {ImGuiKey_RightArrow, GLFW_KEY_RIGHT},
    {ImGuiKey_UpArrow, GLFW_KEY_UP},
    {ImGuiKey_DownArrow, GLFW_KEY_DOWN},
    {ImGuiKey_PageUp, GLFW_KEY_PAGE_UP},
    {ImGuiKey_PageDown, GLFW_KEY_PAGE_DOWN},
    {ImGuiKey_Home, GLFW_KEY_HOME},
    {ImGuiKey_End, GLFW_KEY_END},
    {ImGuiKey_Insert, GLFW_KEY_INSERT},
    {ImGuiKey_Delete, GLFW_KEY_DELETE},
    {ImGuiKey_Backspace, GLFW_KEY_BACKSPACE},
    {ImGuiKey_Space, GLFW_KEY_SPACE},
    {ImGuiKey_Enter, GLFW_KEY_ENTER},
    {ImGuiKey_Escape, GLFW_KEY_ESCAPE},
    {ImGuiKey_LeftCtrl, GLFW_KEY_LEFT_CONTROL},
    {ImGuiKey_LeftShift, GLFW_KEY_LEFT_SHIFT},
    {ImGuiKey_LeftAlt, GLFW_KEY_LEFT_ALT},
    {ImGuiKey_LeftSuper, GLFW_KEY_LEFT_SUPER},
    {ImGuiKey_RightCtrl, GLFW_KEY_RIGHT_CONTROL},
    {ImGuiKey_RightShift, GLFW_KEY_RIGHT_SHIFT},
    {ImGuiKey_RightAlt, GLFW_KEY_RIGHT_ALT},
    {ImGuiKey_RightSuper, GLFW_KEY_RIGHT_SUPER},
    {ImGuiKey_A, GLFW_KEY_A},
    {ImGuiKey_C, GLFW_KEY_C},
    {ImGuiKey_V, GLFW_KEY_V},
    {ImGuiKey_X, GLFW_KEY_X},
    {ImGuiKey_Y, GLFW_KEY_Y},
    {ImGuiKey_Z, GLFW_KEY_Z}
};

std::string locate_hook() {
    char executable[4096];
    if (memscope_get_executable_path(executable, sizeof(executable)) != 0) {
        return {};
    }

    char *separator = std::strrchr(executable, '/');

    if (separator == nullptr) {
        return {};
    }

    *(separator + 1) = '\0';
    return std::string(executable) + MEMSCOPE_HOOK_FILENAME;
}

bool initialize_report(Monitor &monitor) {
    char name[80];
    int length = std::snprintf(name, sizeof(name), "/memscope_gui_%ld", (long)getpid());

    if (length < 0 || static_cast<size_t>(length) >= sizeof(name)) {
        monitor.error = "Não foi possível gerar o nome da memória compartilhada.";
        return false;
    }

    monitor.shm_name = name;
    monitor.shm_fd = shm_open(name, O_CREAT | O_EXCL | O_RDWR, 0600);

    if (monitor.shm_fd < 0) {
        monitor.error = std::string("Falha ao criar memória compartilhada: ") +
            std::strerror(errno);
        return false;
    }

    if (ftruncate(monitor.shm_fd, sizeof(SharedReport)) != 0) {
        monitor.error = std::string("Falha ao dimensionar memória compartilhada: ") +
            std::strerror(errno);
        return false;
    }

    void *mapping = mmap(
        nullptr,
        sizeof(SharedReport),
        PROT_READ | PROT_WRITE,
        MAP_SHARED,
        monitor.shm_fd,
        0
    );

    if (mapping == MAP_FAILED) {
        monitor.error = std::string("Falha ao mapear memória compartilhada: ") +
            std::strerror(errno);
        return false;
    }

    monitor.report = static_cast<SharedReport *>(mapping);
    std::memset(monitor.report, 0, sizeof(*monitor.report));
    monitor.report->magic = MEMSCOPE_REPORT_MAGIC;
    monitor.report->version = MEMSCOPE_REPORT_VERSION;
    monitor.report->live_enabled = 1;
    memscope_report_store_state(monitor.report, REPORT_STATE_INITIALIZING);
    return true;
}

bool launch_target(Monitor &monitor, char **arguments) {
    if (arguments == nullptr || arguments[0] == nullptr || arguments[0][0] == '\0') {
        monitor.error = "Informe o programa ou o caminho completo para iniciar.";
        return false;
    }

    std::string hook = locate_hook();

    if (hook.empty() || access(hook.c_str(), R_OK) != 0) {
        monitor.error = std::string("Não foi possível localizar ") +
            MEMSCOPE_HOOK_FILENAME + " ao lado da interface.";
        return false;
    }

    if (!initialize_report(monitor)) {
        return false;
    }

    const char *existing_preload = std::getenv(MEMSCOPE_PRELOAD_ENV);
    std::string preload = hook;

    if (existing_preload != nullptr && existing_preload[0] != '\0') {
#if defined(__APPLE__)
        preload += ':';
#else
        preload += ' ';
#endif
        preload += existing_preload;
    }

    std::string guardian_preload_entry = "MEMSCOPE_GUARDIAN_PRELOAD=" + preload;
    std::string guardian_shared_memory_entry = "MEMSCOPE_GUARDIAN_SHM_NAME=" + monitor.shm_name;
    std::vector<char *> guardian_environment;

    std::string preload_prefix = std::string(MEMSCOPE_PRELOAD_ENV) + "=";
    for (size_t i = 0; environ[i] != nullptr; ++i) {
        if (std::strncmp(environ[i], "MEMSCOPE_SHM_NAME=", 18) != 0 &&
            std::strncmp(environ[i], preload_prefix.c_str(), preload_prefix.size()) != 0 &&
            std::strncmp(environ[i], "MEMSCOPE_GUARDIAN_PRELOAD=", 26) != 0 &&
            std::strncmp(environ[i], "MEMSCOPE_GUARDIAN_SHM_NAME=", 27) != 0) {
            guardian_environment.push_back(environ[i]);
        }
    }

    guardian_environment.push_back(const_cast<char *>(guardian_preload_entry.c_str()));
    guardian_environment.push_back(const_cast<char *>(guardian_shared_memory_entry.c_str()));
    guardian_environment.push_back(nullptr);

    char executable[4096];
    if (memscope_get_executable_path(executable, sizeof(executable)) != 0) {
        monitor.error = "Não foi possível localizar o executável da interface.";
        return false;
    }

    std::vector<std::string> guardian_arguments;
    guardian_arguments.emplace_back(executable);
    guardian_arguments.emplace_back("--memscope-guardian");
    guardian_arguments.emplace_back(std::to_string(static_cast<long>(getpid())));
    for (char **argument = arguments; *argument != nullptr; ++argument) {
        guardian_arguments.emplace_back(*argument);
    }
    std::vector<char *> guardian_argv;
    guardian_argv.reserve(guardian_arguments.size() + 1);
    for (std::string &argument : guardian_arguments) {
        guardian_argv.push_back(argument.data());
    }
    guardian_argv.push_back(nullptr);

    posix_spawnattr_t attributes;
    int spawn_error = posix_spawnattr_init(&attributes);
    bool attributes_initialized = spawn_error == 0;
    if (spawn_error == 0) {
        spawn_error = posix_spawnattr_setflags(&attributes, POSIX_SPAWN_SETPGROUP);
    }
    if (spawn_error == 0) {
        spawn_error = posix_spawnattr_setpgroup(&attributes, 0);
    }
    if (spawn_error == 0) {
        spawn_error = posix_spawnp(
            &monitor.target_pid,
            executable,
            nullptr,
            &attributes,
            guardian_argv.data(),
            guardian_environment.data()
        );
    }
    if (attributes_initialized) {
        int destroy_error = posix_spawnattr_destroy(&attributes);
        if (spawn_error == 0 && destroy_error != 0) {
            spawn_error = destroy_error;
        }
    }

    if (spawn_error != 0) {
        monitor.error = std::string("Falha ao iniciar o processo monitorado: ") +
            std::strerror(spawn_error);
        return false;
    }

    monitor.running = true;
    monitor.stop_requested = false;
    monitor.has_exit_code = false;
    monitor.exit_code = 0;
    monitor.error.clear();
    monitor.target_command.clear();
    for (char **argument = arguments; *argument != nullptr; ++argument) {
        if (!monitor.target_command.empty()) {
            monitor.target_command += ' ';
        }
        monitor.target_command += *argument;
    }
    monitor.started_at = glfwGetTime();
    monitor.last_sample = 0.0;
    monitor.stats = {};
    monitor.sample_times.clear();
    monitor.sample_bytes.clear();
    monitor.sample_allocations.clear();
    monitor.descendant_count = 0;
    monitor.resident_bytes = 0;
    return true;
}

void stop_target(Monitor &monitor) {
    if (!monitor.running || monitor.stop_requested) {
        return;
    }

    if (kill(-monitor.target_pid, SIGTERM) != 0 && errno != ESRCH) {
        monitor.error = std::string("Falha ao parar o processo monitorado: ") +
            std::strerror(errno);
        return;
    }

    monitor.stop_requested = true;
}

std::vector<char *> split_command(std::string &command, std::vector<std::string> &parts) {
    parts.clear();
    std::string current;
    char quote = '\0';
    bool escaped = false;

    for (char character : command) {
        if (escaped) {
            current += character;
            escaped = false;
        } else if (character == '\\') {
            escaped = true;
        } else if (quote != '\0') {
            if (character == quote) {
                quote = '\0';
            } else {
                current += character;
            }
        } else if (character == '\'' || character == '"') {
            quote = character;
        } else if (std::isspace(static_cast<unsigned char>(character))) {
            if (!current.empty()) {
                parts.push_back(std::move(current));
                current.clear();
            }
        } else {
            current += character;
        }
    }

    if (escaped) {
        current += '\\';
    }
    if (!current.empty()) {
        parts.push_back(std::move(current));
    }

    std::vector<char *> argv;
    argv.reserve(parts.size() + 1);
    for (std::string &part : parts) {
        argv.push_back(part.data());
    }
    argv.push_back(nullptr);
    return argv;
}

static bool read_proc_parent(pid_t pid, pid_t &parent, uint64_t &rss_bytes) {
    parent = -1;
    rss_bytes = 0;

#if defined(__APPLE__)
    struct proc_bsdinfo process_info{};
    int bsd_info_size = proc_pidinfo(
        pid,
        PROC_PIDTBSDINFO,
        0,
        &process_info,
        sizeof(process_info)
    );
    if (bsd_info_size != sizeof(process_info)) {
        return false;
    }

    parent = static_cast<pid_t>(process_info.pbi_ppid);
    struct proc_taskinfo task_info{};
    int task_info_size = proc_pidinfo(
        pid,
        PROC_PIDTASKINFO,
        0,
        &task_info,
        sizeof(task_info)
    );
    if (task_info_size == sizeof(task_info)) {
        rss_bytes = task_info.pti_resident_size;
    }
    return true;
#else
    char path[64];
    std::snprintf(path, sizeof(path), "/proc/%ld/status", (long)pid);
    FILE *status = std::fopen(path, "r");
    if (status == nullptr) {
        return false;
    }

    char line[256];
    while (std::fgets(line, sizeof(line), status) != nullptr) {
        long parent_value = -1;
        if (std::sscanf(line, "PPid: %ld", &parent_value) == 1) {
            if (parent_value < std::numeric_limits<pid_t>::min() ||
                parent_value > std::numeric_limits<pid_t>::max()) {
                std::fclose(status);
                return false;
            }
            parent = static_cast<pid_t>(parent_value);
            continue;
        }
        unsigned long rss_kib = 0;
        if (std::sscanf(line, "VmRSS: %lu kB", &rss_kib) == 1) {
            rss_bytes = static_cast<uint64_t>(rss_kib) * 1024u;
        }
    }
    std::fclose(status);
    return parent >= 0;
#endif
}

void update_process_tree(Monitor &monitor) {
    monitor.descendant_count = 0;
    monitor.resident_bytes = 0;
    if (monitor.target_pid <= 0) {
        return;
    }

    std::vector<pid_t> descendants;
    descendants.push_back(monitor.target_pid);

#if defined(__APPLE__)
    int process_bytes = proc_listpids(PROC_ALL_PIDS, 0, nullptr, 0);
    if (process_bytes <= 0) {
        return;
    }
    std::vector<pid_t> system_pids(
        static_cast<size_t>(process_bytes) / sizeof(pid_t) + 32
    );
    process_bytes = proc_listpids(
        PROC_ALL_PIDS,
        0,
        system_pids.data(),
        static_cast<int>(system_pids.size() * sizeof(pid_t))
    );
    if (process_bytes <= 0) {
        return;
    }
    system_pids.resize(static_cast<size_t>(process_bytes) / sizeof(pid_t));
#else
    DIR *proc = opendir("/proc");
    if (proc == nullptr) {
        return;
    }
#endif

    bool found_new;
    do {
        found_new = false;
#if defined(__APPLE__)
        for (pid_t pid : system_pids) {
            if (pid <= 0) {
                continue;
            }
#else
        dirent *entry;
        while ((entry = readdir(proc)) != nullptr) {
            char *end = nullptr;
            long pid_value = std::strtol(entry->d_name, &end, 10);
            if (end == entry->d_name || *end != '\0') {
                continue;
            }

            pid_t pid = static_cast<pid_t>(pid_value);
#endif
            pid_t parent;
            uint64_t rss;
            if (!read_proc_parent(pid, parent, rss)) {
                continue;
            }
            if (std::find(descendants.begin(), descendants.end(), pid) == descendants.end()) {
                if (std::find(descendants.begin(), descendants.end(), parent) != descendants.end()) {
                    descendants.push_back(pid);
                    found_new = true;
                }
            }
        }
#if !defined(__APPLE__)
        rewinddir(proc);
#endif
    } while (found_new);

    for (pid_t pid : descendants) {
        pid_t parent;
        uint64_t rss;
        if (read_proc_parent(pid, parent, rss)) {
            monitor.resident_bytes += rss;
        }
    }
    monitor.descendant_count = descendants.size() > 1 ? descendants.size() - 1 : 0;
#if !defined(__APPLE__)
    closedir(proc);
#endif
}

void poll_target(Monitor &monitor) {
    if (monitor.running) {
        int status = 0;
        pid_t result = waitpid(monitor.target_pid, &status, WNOHANG);

        if (result == monitor.target_pid) {
            monitor.running = false;
            monitor.has_exit_code = true;
            monitor.exit_code = WIFEXITED(status)
                ? WEXITSTATUS(status)
                : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 1);
        } else if (result < 0 && errno != EINTR) {
            monitor.running = false;
            monitor.error = std::string("Falha ao aguardar o processo monitorado: ") +
                std::strerror(errno);
        }
    }

    update_process_tree(monitor);

    if (monitor.report != nullptr) {
        TrackerStats latest{};

        if (memscope_report_read_snapshot(monitor.report, &latest)) {
            monitor.stats = latest;
        }
    }

    double now = glfwGetTime();

    if (monitor.target_pid > 0 && now - monitor.last_sample >= 0.05) {
        monitor.last_sample = now;
        monitor.sample_times.push_back(now - monitor.started_at);
        monitor.sample_bytes.push_back(
            static_cast<double>(monitor.stats.current_bytes) / (1024.0 * 1024.0)
        );
        monitor.sample_allocations.push_back(static_cast<double>(monitor.stats.total_allocations));

        constexpr size_t max_samples = 1200;

        if (monitor.sample_times.size() > max_samples) {
            monitor.sample_times.erase(monitor.sample_times.begin());
            monitor.sample_bytes.erase(monitor.sample_bytes.begin());
            monitor.sample_allocations.erase(monitor.sample_allocations.begin());
        }
    }
}

void cleanup(Monitor &monitor) {
    if (monitor.running) {
        stop_target(monitor);

        int status = 0;
        for (int attempt = 0; attempt < 100; ++attempt) {
            pid_t result = waitpid(monitor.target_pid, &status, WNOHANG);

            if (result == monitor.target_pid || (result < 0 && errno != EINTR)) {
                monitor.running = false;
                break;
            }

            usleep(10000);
        }

        if (monitor.running) {
            kill(-monitor.target_pid, SIGKILL);
            while (waitpid(monitor.target_pid, &status, 0) < 0 && errno == EINTR) {
            }
            monitor.running = false;
        }
    }

    if (monitor.report != nullptr) {
        munmap(monitor.report, sizeof(SharedReport));
        monitor.report = nullptr;
    }

    if (monitor.shm_fd >= 0) {
        close(monitor.shm_fd);
        monitor.shm_fd = -1;
    }

    if (!monitor.shm_name.empty()) {
        shm_unlink(monitor.shm_name.c_str());
    }
}

void release_target_resources(Monitor &monitor) {
    if (monitor.running) {
        stop_target(monitor);
        int status = 0;
        for (int attempt = 0; attempt < 100 && monitor.running; ++attempt) {
            pid_t result = waitpid(monitor.target_pid, &status, WNOHANG);
            if (result == monitor.target_pid) {
                monitor.running = false;
            } else if (result < 0 && errno != EINTR) {
                monitor.running = false;
            }
            if (monitor.running) {
                usleep(10000);
            }
        }
        if (monitor.running) {
            kill(-monitor.target_pid, SIGKILL);
            while (waitpid(monitor.target_pid, &status, 0) < 0 && errno == EINTR) {
            }
            monitor.running = false;
        }
    }

    if (monitor.report != nullptr) {
        munmap(monitor.report, sizeof(SharedReport));
        monitor.report = nullptr;
    }
    if (monitor.shm_fd >= 0) {
        close(monitor.shm_fd);
        monitor.shm_fd = -1;
    }
    if (!monitor.shm_name.empty()) {
        shm_unlink(monitor.shm_name.c_str());
        monitor.shm_name.clear();
    }
}

void scroll_callback(GLFWwindow *, double, double y_offset) {
    pending_scroll += y_offset;
}

void character_callback(GLFWwindow *, unsigned int codepoint) {
    ImGui::GetIO().AddInputCharacter(codepoint);
}

void update_input(GLFWwindow *window, float delta_time) {
    ImGuiIO &io = ImGui::GetIO();
    int window_width = 0;
    int window_height = 0;
    int framebuffer_width = 0;
    int framebuffer_height = 0;
    glfwGetWindowSize(window, &window_width, &window_height);
    glfwGetFramebufferSize(window, &framebuffer_width, &framebuffer_height);
    io.DisplaySize = ImVec2(static_cast<float>(window_width), static_cast<float>(window_height));
    io.DisplayFramebufferScale = ImVec2(
        window_width > 0 ? static_cast<float>(framebuffer_width) / window_width : 1.0f,
        window_height > 0 ? static_cast<float>(framebuffer_height) / window_height : 1.0f
    );
    io.DeltaTime = delta_time > 0.0f ? delta_time : 1.0f / 60.0f;

    double mouse_x = 0.0;
    double mouse_y = 0.0;
    glfwGetCursorPos(window, &mouse_x, &mouse_y);
    io.AddMousePosEvent(static_cast<float>(mouse_x), static_cast<float>(mouse_y));

    for (int button = 0; button < 5; ++button) {
        io.AddMouseButtonEvent(button, glfwGetMouseButton(window, button) == GLFW_PRESS);
    }

    if (pending_scroll != 0.0) {
        io.AddMouseWheelEvent(0.0f, static_cast<float>(pending_scroll));
        pending_scroll = 0.0;
    }

    for (const KeyMap &key : key_map) {
        io.AddKeyEvent(key.imgui_key, glfwGetKey(window, key.glfw_key) == GLFW_PRESS);
    }

    io.AddKeyEvent(ImGuiMod_Ctrl, glfwGetKey(window, GLFW_KEY_LEFT_CONTROL) == GLFW_PRESS ||
        glfwGetKey(window, GLFW_KEY_RIGHT_CONTROL) == GLFW_PRESS);
    io.AddKeyEvent(ImGuiMod_Shift, glfwGetKey(window, GLFW_KEY_LEFT_SHIFT) == GLFW_PRESS ||
        glfwGetKey(window, GLFW_KEY_RIGHT_SHIFT) == GLFW_PRESS);
    io.AddKeyEvent(ImGuiMod_Alt, glfwGetKey(window, GLFW_KEY_LEFT_ALT) == GLFW_PRESS ||
        glfwGetKey(window, GLFW_KEY_RIGHT_ALT) == GLFW_PRESS);
    io.AddKeyEvent(ImGuiMod_Super, glfwGetKey(window, GLFW_KEY_LEFT_SUPER) == GLFW_PRESS ||
        glfwGetKey(window, GLFW_KEY_RIGHT_SUPER) == GLFW_PRESS);
}

GLuint create_font_texture() {
    unsigned char *pixels = nullptr;
    int width = 0;
    int height = 0;
    ImGui::GetIO().Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);

    GLuint texture = 0;
    glGenTextures(1, &texture);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    glTexImage2D(
        GL_TEXTURE_2D,
        0,
        GL_RGBA,
        width,
        height,
        0,
        GL_RGBA,
        GL_UNSIGNED_BYTE,
        pixels
    );
    ImGui::GetIO().Fonts->SetTexID((ImTextureID)(intptr_t)texture);
    return texture;
}

void render_draw_data(ImDrawData *draw_data) {
    int framebuffer_width = static_cast<int>(draw_data->DisplaySize.x * draw_data->FramebufferScale.x);
    int framebuffer_height = static_cast<int>(draw_data->DisplaySize.y * draw_data->FramebufferScale.y);

    if (framebuffer_width <= 0 || framebuffer_height <= 0) {
        return;
    }

    glViewport(0, 0, framebuffer_width, framebuffer_height);
    glEnable(GL_BLEND);
    glBlendEquation(GL_FUNC_ADD);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glEnable(GL_SCISSOR_TEST);
    glEnable(GL_TEXTURE_2D);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);

    glMatrixMode(GL_PROJECTION);
    glPushMatrix();
    glLoadIdentity();
    glOrtho(
        draw_data->DisplayPos.x,
        draw_data->DisplayPos.x + draw_data->DisplaySize.x,
        draw_data->DisplayPos.y + draw_data->DisplaySize.y,
        draw_data->DisplayPos.y,
        -1.0,
        1.0
    );
    glMatrixMode(GL_MODELVIEW);
    glPushMatrix();
    glLoadIdentity();

    glEnableClientState(GL_VERTEX_ARRAY);
    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
    glEnableClientState(GL_COLOR_ARRAY);

    for (int list_index = 0; list_index < draw_data->CmdListsCount; ++list_index) {
        const ImDrawList *draw_list = draw_data->CmdLists[list_index];
        for (int command_index = 0; command_index < draw_list->CmdBuffer.Size; ++command_index) {
            const ImDrawCmd *command = &draw_list->CmdBuffer[command_index];

            if (command->UserCallback != nullptr) {
                if (command->UserCallback == ImDrawCallback_ResetRenderState) {
                    glEnable(GL_BLEND);
                    glBlendEquation(GL_FUNC_ADD);
                    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
                    glDisable(GL_CULL_FACE);
                    glDisable(GL_DEPTH_TEST);
                    glEnable(GL_SCISSOR_TEST);
                    glEnable(GL_TEXTURE_2D);
                    glEnableClientState(GL_VERTEX_ARRAY);
                    glEnableClientState(GL_TEXTURE_COORD_ARRAY);
                    glEnableClientState(GL_COLOR_ARRAY);
                } else {
                    command->UserCallback(draw_list, command);
                }
                continue;
            }

            ImVec2 clip_min(
                (command->ClipRect.x - draw_data->DisplayPos.x) * draw_data->FramebufferScale.x,
                (command->ClipRect.y - draw_data->DisplayPos.y) * draw_data->FramebufferScale.y
            );
            ImVec2 clip_max(
                (command->ClipRect.z - draw_data->DisplayPos.x) * draw_data->FramebufferScale.x,
                (command->ClipRect.w - draw_data->DisplayPos.y) * draw_data->FramebufferScale.y
            );
            clip_min.x = std::max(clip_min.x, 0.0f);
            clip_min.y = std::max(clip_min.y, 0.0f);
            clip_max.x = std::min(clip_max.x, static_cast<float>(framebuffer_width));
            clip_max.y = std::min(clip_max.y, static_cast<float>(framebuffer_height));

            if (clip_max.x <= clip_min.x || clip_max.y <= clip_min.y) {
                continue;
            }

            glScissor(
                static_cast<int>(clip_min.x),
                framebuffer_height - static_cast<int>(clip_max.y),
                static_cast<int>(clip_max.x - clip_min.x),
                static_cast<int>(clip_max.y - clip_min.y)
            );
            glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(command->GetTexID()));

            const ImDrawVert *vertices = draw_list->VtxBuffer.Data + command->VtxOffset;
            glVertexPointer(
                2,
                GL_FLOAT,
                sizeof(ImDrawVert),
                reinterpret_cast<const char *>(vertices) + offsetof(ImDrawVert, pos)
            );
            glTexCoordPointer(
                2,
                GL_FLOAT,
                sizeof(ImDrawVert),
                reinterpret_cast<const char *>(vertices) + offsetof(ImDrawVert, uv)
            );
            glColorPointer(
                4,
                GL_UNSIGNED_BYTE,
                sizeof(ImDrawVert),
                reinterpret_cast<const char *>(vertices) + offsetof(ImDrawVert, col)
            );

            glDrawElements(
                GL_TRIANGLES,
                static_cast<GLsizei>(command->ElemCount),
                sizeof(ImDrawIdx) == 2 ? GL_UNSIGNED_SHORT : GL_UNSIGNED_INT,
                draw_list->IdxBuffer.Data + command->IdxOffset
            );
        }
    }

    glDisableClientState(GL_COLOR_ARRAY);
    glDisableClientState(GL_TEXTURE_COORD_ARRAY);
    glDisableClientState(GL_VERTEX_ARRAY);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);

    glMatrixMode(GL_MODELVIEW);
    glPopMatrix();
    glMatrixMode(GL_PROJECTION);
    glPopMatrix();
    glMatrixMode(GL_MODELVIEW);
}

void metric_card(const char *label, const char *value, const char *detail, ImVec4 accent) {
    ImGui::TableNextColumn();
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.17f, 0.21f, 0.27f, 1.0f));

    if (ImGui::BeginChild(label, ImVec2(0.0f, 94.0f), true)) {
        ImGui::TextDisabled("%s", label);
        ImGui::Spacing();
        ImGui::PushStyleColor(ImGuiCol_Text, accent);
        ImGui::Text("%s", value);
        ImGui::PopStyleColor();
        ImGui::TextDisabled("%s", detail);
    }

    ImGui::EndChild();
    ImGui::PopStyleColor();
}

std::string format_bytes(uint64_t bytes) {
    char buffer[64];
    if (bytes >= 1024u * 1024u) {
        std::snprintf(buffer, sizeof(buffer), "%.2f MB", static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024u) {
        std::snprintf(buffer, sizeof(buffer), "%.2f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buffer, sizeof(buffer), "%llu B", (unsigned long long)bytes);
    }
    return buffer;
}

void draw_dashboard(Monitor &monitor, bool &window_open) {
    static char command_buffer[1024] = "";
    static std::vector<std::string> command_parts;

    ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin(
        "MemScope",
        &window_open,
        ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
            ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoTitleBar
    );

    ImGui::TextColored(ImVec4(0.33f, 0.75f, 1.0f, 1.0f), "MEMSCOPE");
    ImGui::SameLine();
    ImGui::TextDisabled("/ monitor de alocacoes");
    ImGui::SameLine(0.0f, 24.0f);

    if (monitor.running) {
        ImGui::TextColored(ImVec4(0.25f, 0.86f, 0.57f, 1.0f), "AO VIVO");
        ImGui::SameLine();
        ImGui::TextDisabled("PID %ld", (long)monitor.target_pid);
        ImGui::SameLine();

        float right_edge = ImGui::GetWindowWidth() - 150.0f;
        ImGui::SetCursorPosX(std::max(ImGui::GetCursorPosX(), right_edge));
        if (ImGui::Button("Parar processo")) {
            stop_target(monitor);
        }
    } else if (monitor.has_exit_code) {
        ImGui::TextColored(
            monitor.exit_code == 0 ? ImVec4(0.25f, 0.86f, 0.57f, 1.0f)
                                   : ImVec4(1.0f, 0.42f, 0.36f, 1.0f),
            "FINALIZADO"
        );
        ImGui::SameLine();
        ImGui::TextDisabled("codigo de saida %d", monitor.exit_code);
    } else {
        ImGui::TextColored(ImVec4(1.0f, 0.69f, 0.29f, 1.0f), "AGUARDANDO");
    }

    ImGui::Separator();
    ImGui::Spacing();

    ImGui::TextDisabled("PROCESSO");
    ImGui::SetNextItemWidth(-190.0f);
    ImGui::InputTextWithHint(
        "##process_command",
        "/caminho/programa --argumento valor",
        command_buffer,
        sizeof(command_buffer)
    );
    ImGui::SameLine();
    bool start_clicked = ImGui::Button(monitor.running ? "Reiniciar" : "Iniciar");
    ImGui::SameLine();
    bool clear_clicked = ImGui::Button("Limpar");

    if (clear_clicked) {
        command_buffer[0] = '\0';
        monitor.error.clear();
    }
    if (start_clicked) {
        std::string command(command_buffer);
        if (command.empty() && !monitor.target_command.empty()) {
            command = monitor.target_command;
        }
        std::vector<char *> arguments = split_command(command, command_parts);
        if (arguments.size() > 1) {
            if (monitor.running || monitor.report != nullptr) {
                release_target_resources(monitor);
            }
            if (!launch_target(monitor, arguments.data())) {
                release_target_resources(monitor);
            }
        }
    }

    if (!monitor.target_command.empty()) {
        ImGui::TextDisabled("Alvo: %s", monitor.target_command.c_str());
    }
    ImGui::Spacing();

    if (!monitor.error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.36f, 1.0f));
        ImGui::TextWrapped("%s", monitor.error.c_str());
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    if (monitor.report != nullptr &&
        memscope_report_load_state(monitor.report) == REPORT_STATE_FAILED) {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(1.0f, 0.42f, 0.36f, 1.0f));
        ImGui::TextWrapped("O hook nao conseguiu iniciar o rastreamento neste processo.");
        ImGui::PopStyleColor();
        ImGui::Spacing();
    }

    if (ImGui::BeginTable("summary", 6, ImGuiTableFlags_SizingStretchSame)) {
        metric_card(
            "MEMORIA ATUAL",
            format_bytes(static_cast<uint64_t>(monitor.stats.current_bytes)).c_str(),
            "bytes em alocacoes ativas",
            ImVec4(0.34f, 0.75f, 1.0f, 1.0f)
        );
        metric_card(
            "PICO DE MEMORIA",
            format_bytes(static_cast<uint64_t>(monitor.stats.peak_bytes)).c_str(),
            "maximo observado",
            ImVec4(0.72f, 0.54f, 1.0f, 1.0f)
        );
        metric_card(
            "ALOCACOES ATIVAS",
            std::to_string(monitor.stats.active_allocations).c_str(),
            "blocos ainda rastreados",
            ImVec4(0.30f, 0.84f, 0.59f, 1.0f)
        );
        metric_card(
            "TOTAL DE ALOCACOES",
            std::to_string(monitor.stats.total_allocations).c_str(),
            "malloc + calloc",
            ImVec4(1.0f, 0.72f, 0.34f, 1.0f)
        );
        metric_card(
            "MEMORIA RSS",
            format_bytes(monitor.resident_bytes).c_str(),
            "processo + descendentes",
            ImVec4(0.49f, 0.88f, 0.79f, 1.0f)
        );
        metric_card(
            "PROCESSOS",
            (std::to_string(monitor.descendant_count + (monitor.target_pid > 0 ? 1u : 0u))).c_str(),
            "alvo e processos-filhos",
            ImVec4(0.80f, 0.62f, 0.96f, 1.0f)
        );
        ImGui::EndTable();
    }

    ImGui::Spacing();
    ImGui::Spacing();

    float plot_height = std::max(210.0f, ImGui::GetContentRegionAvail().y * 0.55f);
    if (ImPlot::BeginPlot("Memoria em uso", ImVec2(-1.0f, plot_height))) {
        ImPlot::SetupAxes("tempo (s)", "memoria (MB)");
        double elapsed = std::max(1.0, glfwGetTime() - monitor.started_at);
        ImPlot::SetupAxisLimits(ImAxis_X1, std::max(0.0, elapsed - 30.0), elapsed, ImGuiCond_Always);
        if (!monitor.sample_times.empty()) {
            ImPlot::PlotLine(
                "Bytes ativos",
                monitor.sample_times.data(),
                monitor.sample_bytes.data(),
                static_cast<int>(monitor.sample_times.size())
            );
        }
        ImPlot::EndPlot();
    }

    if (ImPlot::BeginPlot("Atividade de alocacao", ImVec2(-1.0f, 180.0f))) {
        ImPlot::SetupAxes("tempo (s)", "alocacoes acumuladas");
        double elapsed = std::max(1.0, glfwGetTime() - monitor.started_at);
        ImPlot::SetupAxisLimits(ImAxis_X1, std::max(0.0, elapsed - 30.0), elapsed, ImGuiCond_Always);
        if (!monitor.sample_times.empty()) {
            ImPlot::PlotLine(
                "Total",
                monitor.sample_times.data(),
                monitor.sample_allocations.data(),
                static_cast<int>(monitor.sample_times.size())
            );
        }
        ImPlot::EndPlot();
    }

    ImGui::Spacing();
    ImGui::TextDisabled(
        "free: %zu   realloc: %zu   descartadas: %zu   frees desconhecidos: %zu",
        monitor.stats.total_frees,
        monitor.stats.total_reallocations,
        monitor.stats.dropped_allocations,
        monitor.stats.unknown_frees
    );
    ImGui::End();
}

} // namespace

int main(int argc, char **argv) {
    int guardian_result = run_guardian(argc, argv);
    if (guardian_result >= 0) {
        return guardian_result;
    }

    std::signal(SIGINT, handle_shutdown_signal);
    std::signal(SIGTERM, handle_shutdown_signal);

    Monitor monitor;

    if (!glfwInit()) {
        std::fprintf(stderr, "MemScope: nao foi possivel inicializar o GLFW.\n");
        return 1;
    }

    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 2);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 1);
    GLFWwindow *window = glfwCreateWindow(1280, 900, "MemScope - monitor de memoria", nullptr, nullptr);

    if (window == nullptr) {
        std::fprintf(stderr, "MemScope: nao foi possivel criar a janela GLFW.\n");
        glfwTerminate();
        return 1;
    }

    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    glfwSetScrollCallback(window, scroll_callback);
    glfwSetCharCallback(window, character_callback);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImPlot::CreateContext();
    ImGui::StyleColorsDark();
    ImGui::GetStyle().WindowRounding = 8.0f;
    ImGui::GetStyle().FrameRounding = 5.0f;
    ImGui::GetStyle().GrabRounding = 5.0f;
    ImGui::GetStyle().WindowPadding = ImVec2(18.0f, 16.0f);
    ImGui::GetStyle().ItemSpacing = ImVec2(10.0f, 10.0f);

    GLuint font_texture = create_font_texture();

    if (argc >= 2) {
        if (!launch_target(monitor, &argv[1])) {
            std::fprintf(stderr, "MemScope: %s\n", monitor.error.c_str());
            release_target_resources(monitor);
        }
    }

    bool window_open = true;
    double previous_frame = glfwGetTime();

    while (!glfwWindowShouldClose(window) && window_open && !shutdown_requested) {
        glfwPollEvents();
        poll_target(monitor);

        double now = glfwGetTime();
        update_input(window, static_cast<float>(now - previous_frame));
        previous_frame = now;

        ImGui::NewFrame();
        draw_dashboard(monitor, window_open);
        ImGui::Render();

        int framebuffer_width = 0;
        int framebuffer_height = 0;
        glfwGetFramebufferSize(window, &framebuffer_width, &framebuffer_height);
        glViewport(0, 0, framebuffer_width, framebuffer_height);
        glClearColor(0.055f, 0.067f, 0.086f, 1.0f);
        glClear(GL_COLOR_BUFFER_BIT);
        render_draw_data(ImGui::GetDrawData());
        glfwSwapBuffers(window);
    }

    cleanup(monitor);
    glDeleteTextures(1, &font_texture);
    ImPlot::DestroyContext();
    ImGui::DestroyContext();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}
