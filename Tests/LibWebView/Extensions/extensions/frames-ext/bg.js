// Tells a content script which frame and URL the browser took its call to come from.
chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    sendResponse({ frameId: sender.frameId ?? null, url: sender.url ?? null });
});
