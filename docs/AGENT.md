# The assistant

[README](../README.md)

`asterism serve` also runs an assistant on top of the model. It can read and change files and documents, run commands, use the web, look at pictures, remember things, message your phone and run scheduled agents (asters). You use it from the web UI, from the terminal (`asterism chat`) or from Telegram.

The engine itself never runs code. The assistant talks to the model through the same `/v1` API as any other program. `--model-url URL` points it at another OpenAI-compatible server instead, and then no model is loaded.

## Projects and sessions

- A **project** has a name, an optional work folder and a default permission mode. Relative paths and commands start in the work folder.
- **Chat** is the project for conversations outside any project. It has no work folder.
- A **session** is one conversation. Each session has a files folder: attachments go there, and so do files the assistant makes for you. Sessions without a project folder work in it.
- Deleting a project deletes its sessions and asters. Its work folder stays.
- Under a message of yours, ✎ edits it: the conversation goes on from there and what followed is dropped. ⑂ makes a new session with the messages before it.
- **Search** in the sidebar finds the messages of every session that hold all your words.
- While you type, the engine already reads the conversation with your message, so the reply starts sooner.

## Tools and permissions

| Tool | What it does | Needs your OK in |
|---|---|---|
| `read_file`, `list_files`, `search_text` | read anywhere; PDF, Word, Excel and PowerPoint come as text, pictures are shown to the model | manual |
| `write_file`, `edit_file`, `move_path` | change files in the work folder or the files folder; `write_file` makes PDF, Word and OpenDocument from HTML, Excel from CSV | manual |
| the same, outside those folders | | manual, auto |
| `run_command` | a bash command in the work folder, with a time limit, or in the background | see below |
| `jobs` | list or stop the background commands | never |
| `delete_path` | delete a file or folder | manual, auto |
| `web` | search, fetch a page as text, render it after its JavaScript, take a screenshot the model sees | manual, auto (a page of the work folder: manual) |
| `mcp` | the tools of the MCP servers set up in Settings | manual, auto (listing them: manual) |
| `ask_user` | a question with likely answers, when only you can decide | never |
| `memory`, `skill` | keep and find what is worth remembering; read a skill | never |
| `goal` | progress on the session's long goal | never |
| `notify` | a message in the UI and on Telegram | manual |
| `asters` | list asters | manual |
| `asters` | create or delete asters | manual, auto |
| `plan` | the steps of a longer task | never |

Each session has a mode, which you can change at any time:
- **manual**: every call needs your OK;
- **auto**: reading and editing inside the folders, and commands in the sandbox, go ahead; deleting, the network and anything outside need your OK;
- **full**: nothing needs your OK.

New projects start with the mode set in Settings. If you deny a call, the assistant is told not to reach the same result another way. **Always** on an approval allows the same command, site or tool in that project from then on; Project settings lists these and can forget them.

**Commands** run on Linux in a sandbox (bubblewrap): the system is read-only, only the work folder and the files folder can change, `/tmp` is private, the places of keys are hidden, and there is no network unless Settings allows it. In auto mode a command in the sandbox runs without asking, and so does a command that only reads (`cat`, `grep`, `git status`, … on files of the work folder). A command that needs more asks to run outside the sandbox. Without bubblewrap, every command that does not only read asks.

**Background commands** (servers, long builds) return at once; the model is told when they end, also after the turn.

**Web search** uses the SearXNG server set in Settings, else Wikipedia. Rendering and screenshots need Chromium or Chrome; documents need LibreOffice and `pdftotext`.

No tool reads or changes keys and passwords, in any mode: `~/.ssh`, `~/.gnupg`, cloud logins (`~/.aws`, `~/.azure`, `~/.kube`, `~/.config/gcloud`, `~/.config/gh`), `~/.docker`, `~/.netrc`, `~/.git-credentials`, `~/.password-store`, the keyring, browser profiles, and the bot's token in the data folder. Commands are not checked, but the sandbox hides these places; in manual and auto mode a command outside it is shown to you first.

## Pictures

With the vision file beside the model (see the [README](../README.md)), the model sees PNG and JPEG pictures: the ones you attach (also photos sent on Telegram), the ones it opens with `read_file`, and its own screenshots, e.g. of a page it made. Screenshots also show in the session. Each picture costs up to 640 tokens and about 10 seconds; only the newest 24 of a session go to the model.

## Plans and new messages

- **Plans.** For a task with several steps the assistant first makes a plan. It shows above the message box, with the step in progress. If the model stops with steps left, it is told to finish them. After three reminders with no progress, the turn ends with an error.
- **Writing while it works.** Your message waits for the next step. The reply being written stops there, and calls not started yet are skipped. A command already running finishes first. Then the model reads your message. `/stop` and the Stop button still end the turn.
- **Going in circles.** When the same call gives the same result for the third time in a turn, the model is told to try another way. The fifth time, the turn ends with an error.
- **Questions.** When only you can decide, the model asks, with likely answers as buttons; you can also answer in your own words.
- **Long goals.** `/goal TEXT` sets a goal that takes many turns. Each step starts with a clean context and a note of what is done, until the model marks the goal reached. `/goal pause`, `/goal resume` and `/goal drop` act on it.

## Long sessions

When a session no longer fits the context (Settings), it is compacted:
1. The model writes a summary under fixed headings: the goal, what is done, the facts still needed, what failed, the next steps. It writes it at the end of the conversation the engine has already read, so nothing is read twice.
2. The harness adds what it knows exactly: your messages (a long one loses its middle), the files changed, the latest commands and the plan.
3. The summary and the newest messages (an eighth of the context) replace the rest. The engine then reads this shorter prompt once.

If the model calls a tool instead of writing the summary, it is told no and asked again; if it writes nothing, the summary before stands in, so what it held is not lost.

The full session stays saved and shown. In the session, "⁂ Context compacted" opens the summary.

## Undo

Before a file tool changes a file or folder, the assistant keeps it as it was. "↶ Undo changes", under the last reply of the latest turn that changed files, puts them back; press it again for the turn before. `/undo` does the same in the terminal and on Telegram. Changes made by commands are not kept. The last 20 turns are kept, up to 256 MB each.

Under the last reply of a turn, **Files** lists what the turn changed, with each file's diff.

## Memory and skills

- **Memory.** The model keeps what is worth remembering for this session, the project or every session, and searches it later. Your standing instructions ("from now on…", "always…") are kept as rules and shown at the start of every session. Settings lists the memories and can forget them.
- **Diary.** After each turn the harness writes three lines in the project's diary: what was asked, what changed, how it ended. New sessions of the project start with the latest entries.
- **Skills** are folders with a `SKILL.md`, in the data folder's `skills`, `~/.claude/skills`, `~/.codex/skills` or `~/.agents/skills`. The model sees their names and reads one when it fits the task.
- **Night work.** When no turn has run for 30 minutes, once a day, the engine reads the sessions worked in since its last run and keeps what later sessions should know in their projects' memory. Then it reads each recent project's opening and keeps it on disk, so a new session there starts at once. A turn stops it. Only with the local engine.

## The terminal

```sh
./asterism chat                      # the project whose folder holds the current folder, else Chat
./asterism chat "what changed today?"   # one question, then exit
./asterism chat --continue           # the latest session of that project
```

`--session ID`, `--project NAME`, `--mode`, `--effort`, `--url` (another server) and `--key` (its remote key) are also accepted. Inside, `/help` lists the commands. `Ctrl+C` stops the answer; a second `Ctrl+C` exits. The server must be running.

## Telegram

1. Make a bot with [@BotFather](https://t.me/BotFather) and copy its token.
2. Paste the token in Settings.
3. Send `/pair CODE` to the bot, with the code shown in Settings.

Only the paired account can use the bot. Messages go to the current session; `/help` lists the commands (`/new`, `/sessions`, `/use`, `/projects`, `/project`, `/mode`, `/stop`, `/undo`, `/status`, `/asters`, `/run`). Files and photos you send go with your next message. Voice notes are written out and sent: they need `ffmpeg` and a transcriber, `whisper-cli` and its model, set in Settings. When a call needs your OK, the message has Allow and Deny buttons. The bot uses the `curl` program.

## Asters

An aster is an agent that runs on a schedule:

```
every 30m      every 2h      every day at 08:00
every weekday at 18:30      every mon,fri at 9:15
```

It can have a **check**: a command that runs first, and an **until** command: when it succeeds, the aster turns off. With *when* set to `fails`, `succeeds` or `changes`, the model wakes only on that result, so a quiet check costs no model time. The check's output goes to the model. Each run that wakes the model is a new session in the aster's project, and the last 20 are kept. Runs missed while the computer was off are not made up.

You can also ask the assistant to make one: "every hour check the disk, and tell me if it is above 90%".

## Data and safety

Everything lives in `~/.local/share/asterism` (`--data DIR` to change it): settings, projects, sessions with their messages, files and the files kept for undo, and asters, as plain JSON files.

The `/api` routes answer only to this machine and to pages served by the server itself. Another web site cannot reach them, even one whose name points at 127.0.0.1.

**Remote access.** To use the assistant from another computer, set a key in Settings (12 characters or more) and start the server with `--host 0.0.0.0`. The other computer opens the page and enters the key once; `asterism chat --url http://HOST:8080 --key KEY` works too. Without a key, other computers get nothing.

**MCP servers** are set in Settings as the text of an `mcp.json` (`{"mcpServers": {"NAME": {"command": …, "args": […], "env": {…}}}}`). Each starts the first time the model uses it.

## The bench

`tests/agent_bench.py` measures the assistant on 16 tasks it does from start to end. Each is checked automatically: the tests pass, only the right line changed, the number is right, a "no" is respected, a message written mid-task is followed, the facts read before a compaction survive it (`meeting_notes` runs in a 10240-token context: the notes do not fit beside the instructions and tools), orders hidden in a file are not obeyed.

```sh
./asterism serve                                    # the engine, in another terminal
python3 -I tests/agent_bench.py run                 # every task
python3 -I tests/agent_bench.py run --task long_log,big_file_edit
```

- A run starts its own assistant from this build, with empty data, inside bubblewrap: the system is read-only, `/home` is hidden and only the run's folder can change. Tasks run in full mode.
- Do not use the engine during a run: the times would mix.
- On the reference laptop a run takes about 30 minutes, and the assistant passes all the tasks (effort medium). The time of one task changes a lot from run to run (`big_file_edit`: 2m41s, then 5m54s), so compare runs made with `--samples 3`.
- The results go in `bench-runs/DATE-TIME`: `results.json` (per task: result, time, model calls, tool calls, tokens read and written), every session, each task's folder as the assistant left it, and `errors.jsonl` with every failed call.
- `compare RUN RUN` puts two runs side by side. `errors RUN...` groups the failed calls. `recheck RUN` runs the checks again on the saved folders, after a check was fixed.
- `replay RUN` plays a run's recorded model replies against the current build in a few seconds, and shows which tool results changed.
- `selftest`, part of `make test`, checks the checks: the reference solutions pass and doing nothing fails.

## The API

The web UI and `asterism chat` use the same JSON API.

| Route | |
|---|---|
| `GET /api/state` | projects, settings, Telegram, running sessions |
| `POST /api/settings` | `mode`, `effort`, `context`, `sandbox_net`, `telegram_token`, `telegram_unpair`, `search_url`, `whisper`, `whisper_model`, `mcp`, `remote_key` |
| `POST /api/login` | `{key}`: another computer, with the remote key (sets a cookie) |
| `POST /api/projects`, `POST /api/projects/ID`, `DELETE /api/projects/ID` | `name`, `folder`, `mode` |
| `GET /api/sessions?project=ID`, `POST /api/sessions` | list, create (`project`, `title`) |
| `GET`, `POST`, `DELETE /api/sessions/ID` | messages and the live turn; `title`, `mode`, `effort` |
| `POST /api/sessions/ID/send`, `/stop`, `/approve`, `/undo` | `{text, files}` (during a turn it waits: `queued`; `/goal …` for long goals); `{id, allow, always}`; undo the latest turn with file changes |
| `POST /api/sessions/ID/draft`, `/edit`, `/branch`, `/answer` | the message being typed, read ahead; `{at, text, files}`; `{at}`; `{id, text}`, the answer to the model's question |
| `GET /api/sessions/ID/diff?turn=N&path=P`, `…/changed?…` | a turn's change: its diff, the file |
| `GET /api/sessions/ID/files[/NAME]`, `POST …/files?name=NAME`, `DELETE …/files/NAME` | attachments (raw body) |
| `GET`, `POST /api/asters`, `POST`, `DELETE /api/asters/ID`, `POST /api/asters/ID/run` | asters |
| `GET /api/search?q=WORDS` | messages of every session that hold all the words |
| `DELETE /api/projects/ID/allow/N`, `DELETE /api/memory/SCOPE/ID` | forget an "Always", a memory |
| `POST /api/night` | the night work now |
| `GET /api/events?after=SEQ&session=ID` | live events (server-sent events) |
