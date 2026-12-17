"""Check explicit Codex skill expansion with a loopback-only response."""

from http.server import BaseHTTPRequestHandler, HTTPServer
import json
import subprocess
import threading


def verify_codex(root, env, skills):
    bodies = {
        name: (root / ".agents/skills" / name / "SKILL.md")
        .read_text()
        .split("---\n", 2)[2]
        .strip()
        for name in skills
    }
    seen = []

    class Handler(BaseHTTPRequestHandler):
        timeout = 4

        def log_message(self, *args):
            pass

        def do_POST(self):
            if self.path != "/v1/responses":
                self.send_error(404)
                return
            length = int(self.headers["Content-Length"])
            if length > 2**20:
                self.send_error(400)
                return
            request = json.loads(self.rfile.read(length))
            prompt = json.dumps(request["input"], ensure_ascii=False)
            seen.append(
                {
                    name
                    for name, body in bodies.items()
                    if json.dumps(body, ensure_ascii=False)[1:-1] in prompt
                }
            )
            message = dict(
                type="message",
                id="msg_qa",
                role="assistant",
                status="completed",
                content=[
                    dict(type="output_text", text="Skill checked", annotations=[])
                ],
            )
            events = [
                dict(
                    type="response.created",
                    response=dict(id="resp_qa", status="in_progress"),
                ),
                dict(type="response.output_item.done", output_index=0, item=message),
                dict(
                    type="response.completed",
                    response=dict(id="resp_qa", status="completed", output=[message]),
                ),
            ]
            data = "".join(
                f"data: {json.dumps(event)}\n\n" for event in events
            ).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            self.wfile.write(data)

    with HTTPServer(("127.0.0.1", 0), Handler) as server:
        thread = threading.Thread(
            target=server.serve_forever, args=(0.05,), daemon=True
        )
        thread.start()
        try:
            base = f"http://127.0.0.1:{server.server_port}/v1"
            for name in sorted(skills):
                seen.clear()
                response = subprocess.run(
                    [
                        "codex",
                        "exec",
                        "--ephemeral",
                        "--skip-git-repo-check",
                        "--disable",
                        "plugins",
                        "--sandbox",
                        "read-only",
                        "-c",
                        'model_provider="fixture"',
                        "-c",
                        'model_providers.fixture.name="QA"',
                        "-c",
                        f'model_providers.fixture.base_url="{base}"',
                        "-c",
                        'model_providers.fixture.wire_api="responses"',
                        "-c",
                        "model_providers.fixture.supports_websockets=false",
                        f"${name} Review synthetic Telegram fixture c1.",
                    ],
                    cwd=root,
                    env=env,
                    capture_output=True,
                    text=True,
                    timeout=25,
                )
                assert (
                    response.returncode == 0 and "Skill checked" in response.stdout
                ), (response.returncode, len(seen))
                assert seen == [{name}], seen
                print("Codex expanded", name)
        finally:
            server.shutdown()
            thread.join()
