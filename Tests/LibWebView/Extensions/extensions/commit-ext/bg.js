// As each top-level document commits, injects a script into it at once and keeps the URL it ran at, and the mark the
// content script left on the document, if it ran before.
chrome.webNavigation.onCommitted.addListener(async details => {
    if (details.frameId !== 0) return;
    let entry;
    try {
        const results = await chrome.scripting.executeScript({
            target: { tabId: details.tabId, frameIds: [0] },
            func: () => ({ url: location.href, mark: globalThis.commitMark ?? null }),
        });
        entry = { committed: details.url, ran: results.map(result => result.result) };
    } catch (error) {
        entry = { committed: details.url, error: error.message };
    }
    const { injections = [] } = await chrome.storage.local.get("injections");
    injections.push(entry);
    await chrome.storage.local.set({ injections });
});
