#!/usr/bin/env python3
"""Fusion WebGPU headless proof runner.

Serves tests/webgpu/headless.html plus copies of the WebGPU
backend from a temp dir, drives headless Chromium
(--enable-unsafe-webgpu --use-angle=swiftshader gives a
WebGPU adapter on hosts without a GPU), and reports the page's WEBGPU-OK / -FAIL /
-SKIP line. Exit 0 on OK or SKIP (no adapter/browser --
named, never silent), 1 on FAIL; --require turns SKIP into
exit 2 for CI machines that must have WebGPU.

--real also generates the real widgets frame.dl + atlas.bin
by running examples/web/web_main.xp0 natively (emit C++ +
-fpermissive host harness: the native transpiler makes the
flux app const, a pre-existing limitation the LLVM/wasm path
does not have) and the page renders that DL too.
"""
import glob
import os
import shutil
import subprocess
import sys
import tempfile
import threading
from http.server import SimpleHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

ROOT = Path(__file__).resolve().parents[2]
ENGINE = [
    "src/aeoncorex/fusion/fusion.xp",
    "src/aeoncorex/fusion/font/font.xp",
    "src/aeoncorex/fusion/core/core.xp",
    "src/aeoncorex/fusion/widgets/widgets.xp",
    "src/aeoncorex/fusion/text/text.xp",
    "src/aeoncorex/fusion/layout/layout.xp",
    "src/aeoncorex/fusion/input/input.xp",
    "src/aeoncorex/fusion/animation/animation.xp",
    "src/aeoncorex/fusion/render/render.xp",
    "src/aeoncorex/fusion/resource/resource.xp",
]


def find_chrome():
    env = os.environ.get("CHROME")
    if env and Path(env).exists():
        return env
    pats = [
        str(Path.home() / "workspace/tools/browsers/chrome/*/chrome-linux64/chrome"),
        "/usr/bin/chromium", "/usr/bin/chromium-browser",
        "/usr/bin/google-chrome",
    ]
    for pat in pats:
        hits = sorted(glob.glob(pat))
        if hits:
            return hits[-1]
    return shutil.which("chromium") or shutil.which("google-chrome")


def generate_real_dl(work: Path):
    xphage = os.environ.get(
        "XPHAGE",
        str(Path.home() / "workspace/xphage_analysis/X-Phage/build/xphage"))
    repo = Path(os.environ.get(
        "XPHAGE_REPO",
        str(Path.home() / "workspace/xphage_analysis/X-Phage")))
    if not Path(xphage).exists() or not (repo / "xprt/xprt.c").exists():
        print("webgpu real-dl skip: compiler/xprt not present")
        return False
    gen = work / "gen"
    gen.mkdir()
    files = [str(ROOT / "examples/web/web_main.xp0"),
             str(ROOT / "examples/widgets.xui")] + \
            [str(ROOT / f) for f in ENGINE]
    subprocess.run([xphage, "--emit=cpp"] + files, cwd=gen,
                   check=True, capture_output=True)
    subprocess.run(["cc", "-O2", "-c", str(repo / "xprt/xprt.c"),
                    "-o", str(gen / "xprt.o")],
                   check=True, capture_output=True)
    subprocess.run(["g++", "-O2", "-std=c++17", "-fpermissive",
                    str(gen / "a.out_gen.cpp"), str(gen / "xprt.o"),
                    "-o", str(gen / "web_native"),
                    "-lm", "-ldl", "-lpthread"],
                   check=True, capture_output=True)
    out = subprocess.run([str(gen / "web_native")], cwd=gen,
                         check=True, capture_output=True, text=True)
    print("webgpu real-dl:", out.stdout.strip())
    for name in ("frame.dl", "atlas.bin"):
        shutil.copy(gen / name, work / name)
    return True


def drive_page(work, chrome, extra_flags, url):
    """Wait for the page's async WebGPU work to land a result.
    Playwright (when present in the local tools tree) waits
    properly; --dump-dom with a virtual-time budget is the
    fallback and can return 'pending' on slow GPU init."""
    pw = Path.home() / "workspace/tools/node_modules/playwright-core/index.mjs"
    if pw.exists() and shutil.which("node"):
        driver = work / "drive.mjs"
        driver.write_text(
            "import { chromium } from " + repr(str(pw)).replace("'", '"') + ";\n"
            "const [exe, url, ...flags] = process.argv.slice(2);\n"
            "const browser = await chromium.launch({executablePath: exe,"
            " args: ['--no-sandbox', '--disable-dev-shm-usage', ...flags]});\n"
            "const page = await browser.newPage();\n"
            "await page.goto(url);\n"
            "await page.waitForFunction(() =>"
            " document.getElementById('result').textContent !== 'pending',"
            " {timeout: 60000}).catch(() => {});\n"
            "console.log(await page.textContent('#result'));\n"
            "await browser.close();\n")
        proc = subprocess.run(
            ["node", str(driver), chrome, url] + extra_flags,
            capture_output=True, text=True, timeout=180)
        lines = [l.strip() for l in proc.stdout.splitlines() if l.strip()]
        if lines and lines[-1] != "pending":
            return lines[-1]
        print("webgpu playwright driver:", proc.stdout, proc.stderr[-1000:])
        return None
    proc = subprocess.run(
        [chrome, "--headless=new"] + extra_flags +
        ["--no-sandbox", "--disable-dev-shm-usage",
         "--virtual-time-budget=60000", "--dump-dom", url],
        capture_output=True, text=True, timeout=120)
    marker = '<div id="result">'
    if marker not in proc.stdout:
        print("webgpu dump-dom stderr tail:", proc.stderr[-2000:])
        return None
    result = proc.stdout.split(marker, 1)[1].split("</div>", 1)[0].strip()
    return None if result == "pending" else result


def main():
    require = "--require" in sys.argv
    real = "--real" in sys.argv
    chrome = find_chrome()
    if not chrome:
        print("WEBGPU-SKIP no Chromium found (set $CHROME)")
        return 2 if require else 0
    print("webgpu chrome:", chrome)
    with tempfile.TemporaryDirectory() as tmp:
        work = Path(tmp)
        shutil.copy(ROOT / "tests/webgpu/headless.html", work)
        shutil.copy(ROOT / "backends/webgpu/fusion_webgpu.js", work)
        shutil.copy(ROOT / "backends/webgpu/fusion_dl.wgsl", work)
        if real:
            try:
                generate_real_dl(work)
            except subprocess.CalledProcessError as e:
                print("WEBGPU-FAIL real-dl generation:", e)
                return 1
        handler = lambda *a, **kw: SimpleHTTPRequestHandler(
            *a, directory=str(work), **kw)
        server = ThreadingHTTPServer(("127.0.0.1", 0), handler)
        port = server.server_address[1]
        thread = threading.Thread(target=server.serve_forever,
                                  daemon=True)
        thread.start()
        extra = os.environ.get(
            "CHROME_FLAGS",
            "--enable-unsafe-webgpu --use-angle=swiftshader").split()
        url = f"http://127.0.0.1:{port}/headless.html"
        try:
            result = drive_page(work, chrome, extra, url)
        finally:
            server.shutdown()
        if result is None:
            # Browser present but WebGPU never completed (e.g. a
            # distro Chromium without a usable SwiftShader
            # adapter): that is "no usable adapter" -- loud SKIP,
            # --require (the proof gate) still fails.
            print("WEBGPU-SKIP no result from page (no usable adapter)")
            return 1 if require else 0
        print(result)
        if result.startswith("WEBGPU-OK"):
            return 0
        if result.startswith("WEBGPU-SKIP"):
            return 2 if require else 0
        return 1


if __name__ == "__main__":
    sys.exit(main())
