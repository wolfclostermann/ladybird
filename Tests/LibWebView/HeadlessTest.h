/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Vector.h>
#include <LibCore/EventLoop.h>
#include <LibWebView/Application.h>

namespace Test {

class HeadlessApplication : public WebView::Application {
    WEB_VIEW_APPLICATION(HeadlessApplication)

public:
    explicit HeadlessApplication(Optional<ByteString> ladybird_binary_path);

private:
    virtual void create_platform_options(WebView::BrowserOptions&, WebView::RequestServerOptions&, WebView::WebContentOptions&) override;
    virtual Core::EventLoop& create_platform_event_loop() override { return Core::EventLoop::current(); }
    virtual bool should_coordinate_browser_process() const override { return false; }
};

class HeadlessTestEnvironment {
public:
    explicit HeadlessTestEnvironment(StringView name, unsigned timeout_seconds = 60);
    ~HeadlessTestEnvironment();

    HeadlessTestEnvironment(HeadlessTestEnvironment const&) = delete;
    HeadlessTestEnvironment& operator=(HeadlessTestEnvironment const&) = delete;

    ByteString const& directory() const { return m_directory; }

    template<typename ApplicationType = HeadlessApplication>
    ErrorOr<NonnullOwnPtr<ApplicationType>> create_application(ReadonlySpan<StringView> extra_arguments = {})
    {
        // The application keeps the arguments it is created with.
        m_arguments.shrink(1);
        m_arguments.append(extra_arguments.data(), extra_arguments.size());

        // Tests must never read or write the profile of the user running them. Unless the test picks a profile of its
        // own, which must then live in this environment's directory, give it a temporary one.
        if (!selects_profile(extra_arguments))
            m_arguments.append("--temporary-profile"sv);

        auto application = TRY(ApplicationType::create({ .strings = m_arguments }, ladybird_binary_path()));
        TRY(verify_profile_is_isolated());
        return application;
    }

private:
    static Optional<ByteString> ladybird_binary_path();
    static bool selects_profile(ReadonlySpan<StringView> arguments);
    ErrorOr<void> verify_profile_is_isolated() const;

    ByteString m_directory;
    Vector<StringView, 2> m_arguments { "TestLibWebView"sv };
    Core::EventLoop m_event_loop;
};

}
