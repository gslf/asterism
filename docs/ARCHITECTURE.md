# How asterism is built

asterism is one C program, `asterism`, built with CMake. Nothing else needs to
be installed or kept running next to it.

## Folders

| Folder | What is in it |
|---|---|
| `asngn/` | the application: the agent, the terminal chat, the Telegram daemon, the MCP server, setup |
| `modules/core/` | basics everything shares: files, threads, hashing, logs |
| `modules/asmodel/` | runs the models: local files through llama.cpp, or ChatGPT |
| `modules/asper/` | the agent's memory |
| `modules/astools/` | the tools, and the sandbox they run in |
| `modules/aslink/` | Telegram |
| `modules/astime/` | repeated and scheduled tasks |
| `modules/asvault/` | encrypted passwords and tokens |
| `sdk/` | Python and JavaScript clients |
| `third_party/` | llama.cpp and xCDN-C, unchanged (git submodules) |

Each module is a separate library with its own header and its own tests.
Modules never depend on the application.

## Where the data lives

Everything is in one folder, `~/asterism` by default:

| Path | What |
|---|---|
| `config.xcdn` | which models to use, and the settings |
| `models/` | model files |
| `tools/`, `astools.xcdn` | tools, and what they may do ([TOOLS.md](TOOLS.md)) |
| `memory/` | what the agent remembers ([MEMORY.md](MEMORY.md)) |
| `sessions/` | conversations, of every project and the chats |
| `projects/`, `projects.xcdn` | projects |
| `tui.xcdn` | what you chose for the terminal screen |
| `vault/` | encrypted secrets |
| `serve.xcdn`, `serve/` | Telegram settings and state |

The files are plain text, written so that a crash never leaves one half
written.

## Rules the code follows

- **Local first.** Small local models do the routine work. A subscription is
  used only where `config.xcdn` says so.
- **Tools are separate programs.** Each one gets only the permissions it
  declares and you allow. A broken tool cannot crash the agent.
- **It asks before acting.** Changing files, running commands or using the
  internet needs your OK. Text from outside (forwarded messages, web pages,
  other agents) is marked as untrusted; after reading it, the agent asks for
  every such action, with no exceptions.
- **It shows its work.** The plan, the model's reasoning and every tool
  call reach the screen while they happen, not when the task ends.
- **Nothing listens on the network.** The agent fetches its Telegram messages
  itself; no port is opened.
- **The model never sees secrets.** It sees `{{secret:NAME}}`; only the tools
  allowed to use a secret receive its value.
- **Subscriptions only through official programs.** Codex and Claude Code run
  as their own programs, with your own login.
- **Projects keep work in one place.** A session is created inside a
  project and stays there; every session of a project works in the
  project's folder. A session outside any project is a chat and has no
  folder. The engine keeps this rule, so the terminal, Telegram and MCP
  all follow it, and it tells the model where it is in every request.
  Removing a project removes its sessions, never its folder. A deleted
  session leaves nothing behind: its conversation, the notes memory made
  from it and its stored objects go with it. One task at a
  time per project.
- **Tests need no models and no internet.** Models are faked and test servers
  run on the same computer. `ctest --test-dir build` runs everything in
  seconds.

## How a request to the model is built

A model server keeps what it read last and continues from there, as long as
the new request starts with the old one. So, when the model calls tools
natively (`routing.native_actions`), a session only ever adds to what it
sends:

1. the instructions and the tools, the same for every message;
2. the conversation so far, as it was sent: each message, each tool call and
   its result, each answer (`sessions/<name>/native.thread`);
3. last, a few lines that do change: what is done, what is left, and the
   plan the model made.

When the conversation gets too long, its oldest part is dropped in one step
and replaced by what the memory holds about it.

The model may write as much as still fits in its context. If a response
is cut off anyway, nothing in it runs: the model is told and sends smaller
parts. It is asked to plan a longer task first (`asterism_plan`) and to
write long files in parts, so every response is short and you see each step.
`asngn/tests/live_e2e.py` runs such a task against a scripted slow server.

`asngn/tests/prefix_probe.py` measures how much of each request repeats the
one before; the `asngn.native_prefix` test fails if a new message rewrites
the conversation instead of extending it.

## Who decides what

With `routing.classifier: "off"` nothing sorts the request before the model
sees it: the model always has its tools and decides by itself whether to
answer or to act. This is the right setting when one strong model does the
work ([examples/inferenz.xcdn](../examples/inferenz.xcdn)).

The other classifier settings are for small models, where a lighter one
answers the easy requests. A model in the pool may declare `tier`; "one tier
up" then follows that number instead of the order of the list.

`scripts/agent_bench.py` runs a fixed set of tasks against a running model
server and reports which succeeded, how long they took and how many prompt
tokens were read again.
