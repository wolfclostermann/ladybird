document.documentElement.dataset.trust = "content script ran";

const received = [];
chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    received.push(message);
    document.documentElement.dataset.trustReceived = JSON.stringify(received);
    // A message that asks to be held is answered late, so that the browser waits for the answer.
    if (message?.hold !== undefined) {
        setTimeout(() => sendResponse({ from: "content script", held: true }), message.hold);
        return true;
    }
    sendResponse({ from: "content script", echo: message });
});

chrome.runtime.onConnect.addListener(port => {
    port.onMessage.addListener(message => port.postMessage({ from: "content script", echo: message }));
});

const areas = [];
chrome.storage.onChanged.addListener((changes, area) => {
    areas.push(area);
    document.documentElement.dataset.trustStorageAreas = areas.join(" ");
    document.documentElement.dataset.trustStorage = area + " " + JSON.stringify(changes.value?.newValue ?? null);
});
