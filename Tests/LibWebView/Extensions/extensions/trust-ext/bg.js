// Answers messages, and changes storage, sends messages to tabs and injects scripts when asked, so that tests can see
// which renderers the browser tells.
chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    const answer = promise => {
        promise.then(answer => sendResponse({ answer: answer ?? null }), error => sendResponse({ error: error.message }));
        return true;
    };
    if (message?.set !== undefined) {
        chrome.storage.local.set({ value: message.set }).then(() => sendResponse("set"));
        return true;
    }
    if (message?.session !== undefined)
        return answer(chrome.storage.session.set({ value: message.session }));
    if (message?.accessLevel !== undefined)
        return answer(chrome.storage.session.setAccessLevel({ accessLevel: message.accessLevel }));
    if (message?.toTab !== undefined)
        return answer(chrome.tabs.sendMessage(message.toTab, message.message, message.options ?? {}));
    if (message?.connectToTab !== undefined) {
        const port = chrome.tabs.connect(message.connectToTab);
        port.onMessage.addListener(reply => sendResponse({ reply }));
        port.onDisconnect.addListener(() => sendResponse({ disconnected: chrome.runtime.lastError?.message ?? null }));
        port.postMessage("hello");
        return true;
    }
    if (message?.injectWithDelay !== undefined) {
        // NB: The injected function answers late, so that the injection waits.
        return answer(chrome.tabs.query({}).then(tabs => {
            const tab = tabs.find(tab => tab.url?.startsWith(message.injectWithDelay));
            return chrome.scripting.executeScript({ target: { tabId: tab.id }, func: delay => new Promise(resolve => setTimeout(() => resolve("late"), delay)), args: [message.delay] });
        }));
    }
    // A message for the extension's frames, which the background page doesn't answer.
    if (message?.forFrames !== undefined)
        return;
    sendResponse({ echo: message, url: sender.url ?? null, frameId: sender.frameId ?? null, tabId: sender.tab?.id ?? null });
});

chrome.runtime.onConnect.addListener(port => {
    port.onMessage.addListener(message => port.postMessage({ echo: message }));
});
