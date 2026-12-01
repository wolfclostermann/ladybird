// In the top frame, the content script creates an iframe as soon as the document has a root element, as Vimium does for
// its HUD. In each child frame, it calls the extension at once and again one microtask later, before the frame has
// loaded anything, and keeps the answers on the frame's root element for the test to read.
(() => {
    if (window === window.top) {
        if (location.pathname !== "/frames")
            return;
        const observer = new MutationObserver(() => {
            if (!document.documentElement)
                return;
            observer.disconnect();
            const frame = document.createElement("iframe");
            frame.name = "content-script";
            document.documentElement.append(frame);
        });
        observer.observe(document, { childList: true });
        return;
    }

    const url = location.href;
    const call = label => {
        const record = value => document.documentElement?.setAttribute(`data-frames-${label}`, JSON.stringify({ url, ...value }));
        chrome.runtime.sendMessage({}).then(answer => record({ answer }), error => record({ error: error.message }));
    };
    call("at-once");
    Promise.resolve().then(() => call("microtask"));
})();
