// Answers messages, and changes storage when asked, so that tests can see which renderers the browser tells.
chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    if (message?.set !== undefined) {
        chrome.storage.local.set({ value: message.set }).then(() => sendResponse("set"));
        return true;
    }
    sendResponse({ echo: message, url: sender.url ?? null, frameId: sender.frameId ?? null });
});

chrome.runtime.onConnect.addListener(port => {
    port.onMessage.addListener(message => port.postMessage({ echo: message }));
});
