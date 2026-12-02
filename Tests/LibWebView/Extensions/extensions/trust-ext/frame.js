// Records the messages the frame receives, and answers those meant for it alone.
const received = [];
chrome.runtime.onMessage.addListener((message, sender, sendResponse) => {
    received.push(message);
    document.documentElement.dataset.received = JSON.stringify(received);
    if (message?.ping === "frame")
        sendResponse({ from: "extension frame" });
});

chrome.runtime.sendMessage("where").then(answer => {
    document.documentElement.dataset.frameId = answer.frameId;
});
