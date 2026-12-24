// Contextual help stays local. These strings are static HTML, never form values.
#include <string.h>

#include "views.h"

typedef struct {
    const char *id, *title, *body;
} help_topic;

static const help_topic topics[] = {
    {"remote", "Remote access",
     "<p><strong>Remote access</strong> lets you continue your chats on another device in a browser or with "
     "<code>asterism chat</code>. Anyone with the remote key can use your projects, files and tools "
     "within the session’s permissions.</p>"
     "<p><strong>The OpenAI-compatible API</strong> lets apps send prompts to the model. "
     "API keys cannot open your chats.</p>"
     "<h4>What happens when I turn it off?</h4>"
     "<p>Asterism removes the remote key and blocks new remote assistant requests. "
     "The listening address, Telegram and API settings stay unchanged.</p>"
     "<h4>Connecting over a private network</h4>"
     "<ol><li>Save a remote key. If the API shares the web port, protect it with its own API keys or disable it.</li>"
     "<li>Run <code>asterism stop</code>, then <code>asterism serve --host LAN_IP</code>. "
     "Replace <code>LAN_IP</code> with this computer’s private IP address.</li>"
     "<li>Open <code>http://LAN_IP:8080</code> on the other device, adjusting the port if needed. "
     "Enter the remote key. The browser remembers it in a cookie.</li></ol>"
     "<p>Use a trusted network. Plain HTTP leaves the key and messages unencrypted.</p>"},
    {"telegram", "Telegram",
     "<p>Use a private Telegram bot to send messages and files to your assistant. Messages pass through Telegram. "
     "You can leave Remote access off and keep the web server local.</p>"
     "<h4>Pair your account</h4>"
     "<p>Save the bot token from BotFather. Send the displayed <code>/pair</code> command to your bot in a private chat. "
     "Keep both the token and the pairing code secret.</p>"
     "<p>Only the paired account can use the assistant through this bot. Unpair removes that account’s access. "
     "Changing the bot token requires pairing again.</p>"},
    {"api", "OpenAI-compatible API",
     "<p>Choose this for an app or script that sends prompts to the model. Copy the base URL into the client "
     "and give it an API key if required. The client supplies its own conversation history.</p>"
     "<p>To open your Asterism chats from another device, use <strong>Settings → Access → Remote access</strong>. "
     "An API key cannot sign you in to the assistant.</p>"
     "<h4>Which port should I use?</h4>"
     "<p>Leave the port blank to share the web server’s address and port. If other devices can reach that address, "
     "they can reach these API routes even when Remote access is off.</p>"
     "<p>Enter a separate port to keep the three listed routes on this computer only. "
     "Turning off Enable API disables those routes. The assistant and the separate <code>/v1/messages</code> route remain available.</p>"},
    {"keys", "API keys",
     "<p>Generate one key per client, such as a code editor or a script. Copy it when it appears and paste it into "
     "the client’s API key field. Asterism shows the full key only once.</p>"
     "<h4>When is a key required?</h4>"
     "<p>Completions accept requests without a key until you generate the first one or configure "
     "<code>--api-key</code>. After that, clients must send a valid bearer key.</p>"
     "<p>Revoke blocks new requests using that key. Revoking the last key keeps authentication on. "
     "A key set with <code>--api-key</code> stays valid until you change it at startup.</p>"
     "<p>These keys grant model access. The assistant uses a separate remote key for your chats and tools.</p>"},
    {"logging", "Request log",
     "<p>Use the log to check whether a client reached the API, how long a request took and whether it succeeded.</p>"
     "<p>Asterism keeps the last 100 completed requests in memory, including the route, status, duration and token "
     "counts when available. It excludes prompts, replies, headers and keys.</p>"
     "<p>Clear log removes the entries and keeps recording. Turning logging off and selecting Apply also clears "
     "the entries. The request and error counters reset when the server restarts.</p>"},
    {"sandbox", "Sandbox",
     "<p>The sandbox limits what commands started by the assistant can read, change and connect to.</p>"
     "<p><strong>Network for commands</strong> lets sandboxed commands make network connections, for example to "
     "download a package. A command could also send data it can read to another computer.</p>"
     "<p>This setting does not open the web interface or API to other devices. When the sandbox is off, "
     "its restrictions do not apply.</p>"},
    {"tools", "Tools",
     "<p><strong>Search server</strong> sends web searches to your SearXNG instance. Leave it blank to use Wikipedia.</p>"
     "<p><strong>Transcriber</strong> needs the paths to the whisper-cli program and its model to turn voice notes into text.</p>"
     "<p><strong>MCP servers</strong> provide extra tools to the assistant. Each entry can start a program on this computer. "
     "Only add commands and packages you trust.</p>"},
    {"defaults", "New sessions",
     "<p><strong>Permissions</strong> control when the assistant asks before using tools. New projects inherit this "
     "default. You can change permissions in a project or an individual chat.</p>"
     "<p><strong>Thinking</strong> controls how much reasoning a supported model can use before answering. "
     "Higher settings can take longer.</p>"
     "<p><strong>Context</strong> is the token budget for the conversation the model sees at once. "
     "When it fills up, Asterism summarizes earlier turns and keeps the full history in the chat.</p>"},
    {"inference", "Inference",
     "<p>The <strong>engine</strong> runs the model on your hardware. The <strong>model</strong> generates the replies. "
     "Choose a combination that fits your available disk space and memory.</p>"
     "<p>Activation can download missing files. You can browse chats and settings while the model loads. "
     "Generation becomes available when both indicators are ready.</p>"},
    {"sampling", "Sampling",
     "<p>These controls affect how the model picks the next piece of text. For more predictable replies, "
     "try lowering <strong>Temperature</strong> first. At zero, the most likely choice wins.</p>"
     "<p><strong>Top K</strong> limits how many choices remain. <strong>Top P</strong> keeps the most likely choices "
     "until their combined probability reaches the threshold.</p>"
     "<p><strong>Min P</strong> compares each choice to the most likely one. At 0.1, a choice needs at least "
     "one tenth of the leading choice’s probability. Change one setting at a time to see its effect.</p>"},
    {"memory", "Memory",
     "<p>Saved facts and rules can guide future replies. A project entry applies within that project. "
     "Entries under <strong>Every project</strong> can affect other projects too.</p>"
     "<p>Forget removes the saved entry. The messages that originally mentioned it remain in the conversation.</p>"},
    {"skills", "Skills",
     "<p>Skills are reusable instructions for specific tasks. The assistant sees the available names and can "
     "read a skill’s <code>SKILL.md</code> when it fits your request.</p>"
     "<p>Skills guide the assistant’s work. Session permissions still control when tools need your approval.</p>"},
};

static const help_topic *topic_for(const char *id) {
    for (size_t i = 0; i < sizeof(topics) / sizeof(topics[0]); i++)
        if (!strcmp(id, topics[i].id)) return &topics[i];
    return NULL;
}

void help_button(buf *b, const char *id) {
    const help_topic *t = topic_for(id);
    if (!t) return;
    buf_f(b, "<button type=\"button\" class=\"help\" data-a=\"help\" data-v=\"%s\" aria-haspopup=\"dialog\" "
             "aria-label=\"Help for %s\" title=\"Help for %s\"><span>?</span></button>", t->id, t->title, t->title);
}

void help_heading(buf *b, const char *id) {
    const help_topic *t = topic_for(id);
    if (!t) return;
    buf_f(b, "<div class=\"help-heading\"><h3>%s</h3>", t->title);
    help_button(b, id);
    buf_s(b, "</div>");
}

void view_help(buf *b) {
    const help_topic *t = topic_for(S.modal_id);
    if (!t) return;
    buf_f(b, "<div class=\"overlay\" data-a=\"close\"><div class=\"dialog help-dialog\" role=\"dialog\" "
             "aria-modal=\"true\" aria-labelledby=\"help-title\" data-a=\"noop\">"
             "<div class=\"help-heading\"><h3 id=\"help-title\">%s</h3>"
             "<button class=\"plain\" data-a=\"close\" aria-label=\"Close help\">"
             "<svg class=\"ico\"><use href=\"#i-x\"/></svg></button></div>%s</div></div>", t->title, t->body);
}
