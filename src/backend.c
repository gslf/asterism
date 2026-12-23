// Only called in a supervised subprocess. All paths, commands and arguments
// derive from the embedded catalog. Environment changes stay in this process.
#include "backend.h"
#include "agent/os.h"
#include "agent/store.h"
#include "fetch.h"
#include "util.h"
#ifdef _WIN32
#include <windows.h>
#define setenv(k,v,overwrite) _putenv_s(k,v)
#else
#include <unistd.h>
#endif

bool backend_modelfile(const jval *entry, const char *dir, char *file, size_t cap, const char *data_dir) {
    static const char qwen[] = {
#embed "qwen2.5.Modelfile"
        , 0};
    char spec[sizeof(qwen) + 256];
    if (snprintf(file, cap, "%s/Modelfile", dir) >= (int)cap) return false;
    settings st;
    settings_read(data_dir && *data_dir ? data_dir : NULL, &st);
    snprintf(spec, sizeof(spec), "FROM ./%s\nPARAMETER min_p %.9g\nPARAMETER top_k %d\n%s",
             json_get(entry, "files")->child->key, st.min_p, st.top_k, qwen);
    return os_write_file(file, spec, strlen(spec));
}

int backend_helper(const char *action, const char *engine, const char *id, char *port, bool cuda, const char *data_dir) {
    static const char script[] = {
#embed "backend.sh"
        , 0};
    const jval *entry = catalog_find(engine, id);
    char dir[4096], file[4300], host[64], registry[4200];
    if (!entry || !catalog_dir(dir, sizeof(dir), engine, entry)) return 1;
    if (!strcmp(action, "fetch")) {
        char err[512];
        if (asterism_fetch_model(entry, dir, err, sizeof(err))) return 0;
        fprintf(stderr, "asterism: %s\n", err);
        return 1;
    }
    if (!strcmp(action, "start")) {
        char self[4300];
#ifdef _WIN32
        GetModuleFileNameA(NULL, self, sizeof(self));
#else
        strcpy(self, "/proc/self/exe");
#endif
        char *install[] = {self, "__backend", "prepare", (char *)engine, (char *)id, port, cuda ? "cuda" : "cpu", NULL};
        if (run_program(install)) return 1;
        action = "serve";
    }
    bool ollama = !strcmp(engine, "ollama"), prepare = !strcmp(action, "prepare");
    if (!ollama && strcmp(engine, "vllm")) return 1;
    // The supervisor reads only the current prepare child's progress files.
    // WSL starts in the Windows model directory, so use a relative path there.
    char progress[4200];
#ifdef _WIN32
    snprintf(progress, sizeof(progress), "%s.ast-progress-%lu", ollama ? "" : "./", (unsigned long)GetCurrentProcessId());
#else
    snprintf(progress, sizeof(progress), "%s/.ast-progress-%d", dir, (int)getpid());
#endif
    char *args[40];
    int n = 0;
    if (ollama) {
        snprintf(host, sizeof(host), "127.0.0.1:%s", port);
        snprintf(registry, sizeof(registry), "%s/registry", dir);
        setenv("OLLAMA_HOST", host, 1);
        setenv("OLLAMA_MODELS", registry, 1);
        setenv("OLLAMA_NO_CLOUD", "1", 1);
        setenv("OLLAMA_NUM_PARALLEL", "1", 1);
        setenv("OLLAMA_CONTEXT_LENGTH", "32768", 1);
    }
#ifdef _WIN32
    char exe[4300];
    for (char *p = dir; *p; ++p) if (*p == '/') *p = '\\';
    if (ollama) {
        if (SearchPathA(NULL, "ollama.exe", NULL, sizeof(exe), exe, NULL)) {
            if (prepare) return 0;
        } else {
            const char *home = getenv("LOCALAPPDATA");
            if (!home) return 1;
            snprintf(exe, sizeof(exe), "%s\\asterism\\runtimes\\ollama-0.40.25\\ollama.exe", home);
            if (prepare) {
                static const char ps[] = {
#embed "ollama.ps1"
                    , 0};
                snprintf(file, sizeof(file), "%s\\install.ps1", dir);
                if (!os_write_file(file, ps, sizeof(ps)-1)) return 1;
                char *install[] = {"powershell.exe","-NoProfile","-NonInteractive","-File",file,progress,NULL};
                return run_program(install);
            }
        }
        args[n++] = exe;
    } else {
        snprintf(file, sizeof(file), "%s\\backend.sh", dir);
        if (!os_write_file(file, script, sizeof(script)-1)) return 1;
        args[n++] = "wsl.exe"; args[n++] = "--cd"; args[n++] = dir; args[n++] = "--exec";
        args[n++] = "sh"; args[n++] = "./backend.sh"; args[n++] = (char *)action; args[n++] = "vllm";
    }
#else
    args[n++] = "sh"; args[n++] = "-c"; args[n++] = (char *)script; args[n++] = "asterism";
    args[n++] = (char *)action; args[n++] = (char *)engine;
#endif
    if (!ollama) args[n++] = cuda ? "cuda" : "cpu";
    if (prepare) args[n++] = progress;
    if (!prepare) {
        if (ollama && !strcmp(action, "import")) {
            if (!backend_modelfile(entry, dir, file, sizeof(file), data_dir)) return 1;
            args[n++] = "create"; args[n++] = (char *)id; args[n++] = "-f"; args[n++] = file;
        } else if (strcmp(action, "serve")) return 1;
        else if (ollama) args[n++] = "serve";
        else {
            char *opts[] = {"serve",
#ifdef _WIN32
                ".",
#else
                dir,
#endif
                "--host", "127.0.0.1", "--port", port, "--served-model-name", (char *)id,
                "--enable-auto-tool-choice", "--tool-call-parser", "hermes", "--dtype", cuda ? "half" : "bfloat16",
                "--max-logprobs", "-1", "--max-model-len", "32768", "--max-num-seqs", "1", "--enforce-eager",
                NULL};
            for (int i = 0; opts[i]; i++) args[n++] = opts[i];
            if (cuda) {
                args[n++] = "--kv-cache-memory-bytes";
                args[n++] = json_int(json_get(entry, "vram_gib"), 0) <= 8 ? "1342177280" : "2684354560";
            }
        }
    }
    args[n] = NULL;
#ifdef _WIN32
    return run_program(args);
#else
    execvp(args[0], args);
    return 127;
#endif
}
