document.documentElement.dataset.trust = "content script ran";

chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    sendResponse({ from: "content script", echo: message });
});

chrome.storage.onChanged.addListener((changes, area) => {
    document.documentElement.dataset.trustStorage = area + " " + JSON.stringify(changes.value?.newValue ?? null);
});
