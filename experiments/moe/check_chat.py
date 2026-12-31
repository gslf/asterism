"""Check the Qwen4 worker against the official tokenizer-compat template."""
import json
from pathlib import Path
import subprocess

from transformers.utils.chat_template_utils import render_jinja_template

template = Path("models/q4/chat_template.jinja").read_text()
tools = [{"type": "function", "function": {"name": "lookup", "parameters": {"type": "object"}}}]
base = [{"role": "developer", "content": "Answer briefly."}, {"role": "user", "content": "  Caffè?  "}]
turns = base + [{"role": "assistant", "reasoning_content": "check", "content": "ok",
                 "tool_calls": [{"type": "function", "function": {"name": "lookup", "arguments": {"term": "caffè"}}}]},
                {"role": "tool", "content": "yes"}]
for effort in [None, "high", "xhigh", "low", "off"]:
    for messages, schema in [(base, None), (turns, tools)]:
        expected = render_jinja_template(conversations=[messages], tools=schema, chat_template=template,
                                         reasoning_effort=effort, add_generation_prompt=True)[0][0]
        request = dict(messages=messages, tools=schema, effort=effort)
        actual = subprocess.check_output(["build/test_qwen4_chat"], input=json.dumps(request).encode()).decode()
        assert actual == expected + "\0", (actual, expected)
print("Qwen4 chat matches tokenizer-compat on all ten cases")
