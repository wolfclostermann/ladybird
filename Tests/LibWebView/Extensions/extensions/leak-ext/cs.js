// What a benign content script does that hands the page values of its world (test-webdriver-extensions.py,
// check_isolated_world_values_stay): the page tries each for a way to the content script's chrome.
const button = document.createElement("button");
button.id = "cs-button";
button.onclick = () => {};
document.body.append(button);

document.dispatchEvent(new CustomEvent("cs-ready", { detail: { ok: true, fn() {} } }));
window.dispatchEvent(new MessageEvent("message", { data: { ok: true } }));
window.dispatchEvent(new ErrorEvent("error", { error: new Error("cs error") }));
const promise = Promise.reject(new Error("cs rejection"));
promise.catch(() => {});
window.dispatchEvent(new PromiseRejectionEvent("unhandledrejection", { promise, reason: { ok: true } }));
document.documentElement.setAttribute("data-leak-cs", "done");
