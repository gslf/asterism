# The assistant

[README](../README.md)

`asterism serve` also runs an assistant on top of the model. It can read and change files, run commands, fetch web pages, message your phone and run scheduled agents (asters). You use it from the web UI, from the terminal (`asterism chat`) or from Telegram.

The engine itself never runs code. The assistant talks to the model through the same `/v1` API as any other program. `--model-url URL` points it at another OpenAI-compatible server instead, and then no model is loaded.

## Projects and sessions

- A **project** has a name, an optional work folder and a default permission mode. Relative paths and commands start in the work folder.
- **Chat** is the project for conversations outside any project. It has no work folder.
- A **session** is one conversation. Each session has a files folder: attachments go there, and so do files the assistant makes for you. Sessions without a project folder work in it.
- Deleting a project deletes its sessions and asters. Its work folder stays.

## Tools and permissions

| Tool | What it does | Needs your OK in |
|---|---|---|
| `read_file`, `list_files`, `search_text` | read anywhere | manual |
| `write_file`, `edit_file`, `move_path` | change files in the work folder or the files folder | manual |
| the same, outside those folders | | manual, auto |
| `run_command` | a bash command in the work folder, with a time limit | manual, auto |
| `delete_path` | delete a file or folder | manual, auto |
| `fetch_url` | download a web page as text (needs `curl`) | manual, auto |
| `notify` | a message in the UI and on Telegram | manual |
| `asters` | list asters | manual |
| `asters` | create or delete asters | manual, auto |
| `plan` | the steps of a longer task | never |

Each session has a mode, which you can change at any time:
- **manual**: every call needs your OK;
- **auto**: reading and editing inside the folders go ahead; commands, deleting, the network and anything outside need your OK;
- **full**: nothing needs your OK.

New projects start with the mode set in Settings. If you deny a call, the assistant is told not to reach the same result another way.

## Plans and new messages

- **Plans.** For a task with several steps the assistant first makes a plan. It shows above the message box, with the step in progress. If the model stops with steps left, it is told to finish them. After three reminders with no progress, the turn ends with an error.
- **Writing while it works.** Your message waits for the next step. The reply being written stops there, and calls not started yet are skipped. A command already running finishes first. Then the model reads your message. `/stop` and the Stop button still end the turn.

## The terminal

```sh
./asterism chat                      # the project whose folder holds the current folder, else Chat
./asterism chat "what changed today?"   # one question, then exit
./asterism chat --continue           # the latest session of that project
```

`--session ID`, `--project NAME`, `--mode`, `--effort` and `--url` (another server) are also accepted. Inside, `/help` lists the commands. `Ctrl+C` stops the answer; a second `Ctrl+C` exits. The server must be running.

## Telegram

1. Make a bot with [@BotFather](https://t.me/BotFather) and copy its token.
2. Paste the token in Settings.
3. Send `/pair CODE` to the bot, with the code shown in Settings.

Only the paired account can use the bot. Messages go to the current session; `/help` lists the commands (`/new`, `/sessions`, `/use`, `/projects`, `/project`, `/mode`, `/stop`, `/status`, `/asters`, `/run`). Files and photos you send go with your next message. When a call needs your OK, the message has Allow and Deny buttons. The bot uses the `curl` program.

## Asters

An aster is an agent that runs on a schedule:

```
every 30m      every 2h      every day at 08:00
every weekday at 18:30      every mon,fri at 9:15
```

It can have a **check**: a command that runs first. With *when* set to `fails`, `succeeds` or `changes`, the model wakes only on that result, so a quiet check costs no model time. The check's output goes to the model. Each run that wakes the model is a new session in the aster's project, and the last 20 are kept. Runs missed while the computer was off are not made up.

You can also ask the assistant to make one: "every hour check the disk, and tell me if it is above 90%".

## Data and safety

Everything lives in `~/.local/share/asterism` (`--data DIR` to change it): settings, projects, sessions with their messages and files, and asters, as plain JSON files.

The `/api` routes answer only to this machine and to pages served by the server itself. Another web site cannot reach them, even one whose name points at 127.0.0.1.

## The API

The web UI and `asterism chat` use the same JSON API.

| Route | |
|---|---|
| `GET /api/state` | projects, settings, Telegram, running sessions |
| `POST /api/settings` | `mode`, `effort`, `context`, `telegram_token`, `telegram_unpair` |
| `POST /api/projects`, `POST /api/projects/ID`, `DELETE /api/projects/ID` | `name`, `folder`, `mode` |
| `GET /api/sessions?project=ID`, `POST /api/sessions` | list, create (`project`, `title`) |
| `GET`, `POST`, `DELETE /api/sessions/ID` | messages and the live turn; `title`, `mode`, `effort` |
| `POST /api/sessions/ID/send`, `/stop`, `/approve` | `{text, files}` (during a turn it waits: `queued`); `{id, allow}` |
| `GET /api/sessions/ID/files[/NAME]`, `POST …/files?name=NAME`, `DELETE …/files/NAME` | attachments (raw body) |
| `GET`, `POST /api/asters`, `POST`, `DELETE /api/asters/ID`, `POST /api/asters/ID/run` | asters |
| `GET /api/events?after=SEQ&session=ID` | live events (server-sent events) |
