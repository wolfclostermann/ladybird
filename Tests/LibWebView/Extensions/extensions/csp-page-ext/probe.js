// Tries what the extension's Content Security Policy forbids, and keeps what happened for the test to read.
window.probe = { ran: true, violations: [] };
document.addEventListener("securitypolicyviolation", event => window.probe.violations.push(event.effectiveDirective));

const blocked = run => {
    try {
        run();
        return false;
    } catch (error) {
        return error instanceof EvalError || error.name === "EvalError";
    }
};
window.probe.evalBlocked = blocked(() => eval("1"));
window.probe.functionBlocked = blocked(() => new Function("return 1"));

// The smallest module: the magic number and version 1.
const module = new Uint8Array([0x00, 0x61, 0x73, 0x6d, 0x01, 0x00, 0x00, 0x00]);
window.probe.wasm = "pending";
WebAssembly.compile(module).then(() => window.probe.wasm = "compiled", error => window.probe.wasm = `refused: ${error.name}`);

// Script from elsewhere, whose URL the test gives in the page's query.
const remote = new URLSearchParams(location.search).get("remote");
if (remote) {
    const script = document.createElement("script");
    script.src = remote;
    script.onload = () => window.probe.remote = "loaded";
    script.onerror = () => window.probe.remote = "refused";
    document.documentElement.append(script);
}
