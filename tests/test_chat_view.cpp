// Done checks CV1 and CV2 of docs/design/chat-markdown-chrome.md, section 1.4: the composer
// line and the history detail, both in the window-free chat_view module.
#include <doctest/doctest.h>

#include <string>

#include <app/chat_view.h>
#include <nexus/session.h>

using namespace nexus;
using namespace nexus::app;

namespace {

bool has(const std::string& text, const std::string& part) {
  return text.find(part) != std::string::npos;
}

Continuation continuation(ContinueMode mode, const std::string& title,
                          const std::string& workspace, const std::string& provider,
                          const std::string& reason = {}) {
  Continuation out;
  out.mode = mode;
  out.title = title;
  out.workspace = workspace;
  out.provider = provider;
  out.reason = reason;
  return out;
}

}  // namespace

TEST_CASE("CV1 composer_view for new chat, resume, replay, blocked, busy and an empty prompt") {
  SUBCASE("a new chat") {
    const ComposerView view = composer_view(continuation(ContinueMode::none, "", "", ""),
                                            RunStatus::idle, false, true, "Claude", "C:/work");
    CHECK(view.target == "New chat in C:/work");
    CHECK(view.note.empty());
    CHECK_FALSE(view.blocked);
    CHECK(view.can_send);
    CHECK_FALSE(view.offer_fresh);
    CHECK(view.can_start_new);
  }
  SUBCASE("a resumed chat") {
    const ComposerView view =
        composer_view(continuation(ContinueMode::resume, "A chat", "C:/chat", "claude"),
                      RunStatus::done, false, true, "Claude", "C:/chat");
    CHECK(view.target == "Continues \"A chat\" with Claude in C:/chat");
    CHECK(view.note.empty());
    CHECK_FALSE(view.blocked);
    CHECK(view.can_send);
    CHECK_FALSE(view.offer_fresh);
    CHECK(view.can_start_new);
  }
  SUBCASE("a replayed chat shows its reason under the line") {
    const std::string reason = "Codex is not available. Claude gets the earlier messages as text.";
    const ComposerView view = composer_view(
        continuation(ContinueMode::replay, "Old chat", "C:/old", "claude", reason),
        RunStatus::done, false, true, "Claude", "C:/old");
    CHECK(view.target == "Continues \"Old chat\" with Claude in C:/old");
    CHECK(view.note == reason);
    CHECK_FALSE(view.blocked);
    CHECK(view.can_send);
    CHECK_FALSE(view.offer_fresh);
    CHECK(view.can_start_new);
  }
  SUBCASE("a blocked chat never offers Send") {
    const std::string reason = "The folder of this chat does not exist: C:/gone";
    const ComposerView view = composer_view(
        continuation(ContinueMode::none, "A chat", "C:/gone", "", reason), RunStatus::cancelled,
        false, true, "Claude", "C:/gone");
    CHECK(view.blocked);
    CHECK_FALSE(view.can_send);
    CHECK(view.note == reason);
    CHECK_FALSE(view.offer_fresh);
    // The New chat button is not disabled by a blocked chat.
    CHECK(view.can_start_new);
  }
  SUBCASE("busy disables Send and New chat") {
    const ComposerView view =
        composer_view(continuation(ContinueMode::resume, "A chat", "C:/chat", "claude"),
                      RunStatus::running, true, true, "Claude", "C:/chat");
    CHECK_FALSE(view.can_send);
    CHECK_FALSE(view.can_start_new);
    CHECK_FALSE(view.offer_fresh);
  }
  SUBCASE("an empty prompt cannot be sent, but a new chat is still offered") {
    const ComposerView view =
        composer_view(continuation(ContinueMode::resume, "A chat", "C:/chat", "claude"),
                      RunStatus::done, false, false, "Claude", "C:/chat");
    CHECK_FALSE(view.can_send);
    CHECK(view.can_start_new);
  }
}

TEST_CASE("CV2 offer_fresh only for a failed run with resume; history_detail for 1 and 3 runs") {
  SUBCASE("offer_fresh") {
    const Continuation resumed = continuation(ContinueMode::resume, "A chat", "C:/chat", "claude");
    CHECK(composer_view(resumed, RunStatus::failed, false, true, "Claude", "C:/chat").offer_fresh);
    CHECK_FALSE(
        composer_view(resumed, RunStatus::done, false, true, "Claude", "C:/chat").offer_fresh);
    CHECK_FALSE(
        composer_view(resumed, RunStatus::cancelled, false, true, "Claude", "C:/chat").offer_fresh);
    CHECK_FALSE(
        composer_view(resumed, RunStatus::running, false, true, "Claude", "C:/chat").offer_fresh);

    const Continuation replayed = continuation(ContinueMode::replay, "A chat", "C:/chat",
                                               "claude", "Claude is not available. Codex gets "
                                                          "the earlier messages as text.");
    CHECK_FALSE(
        composer_view(replayed, RunStatus::failed, false, true, "Claude", "C:/chat").offer_fresh);

    const Continuation blocked =
        continuation(ContinueMode::none, "A chat", "C:/chat", "", "reason");
    CHECK_FALSE(
        composer_view(blocked, RunStatus::failed, false, true, "Claude", "C:/chat").offer_fresh);
  }

  SUBCASE("history_detail with one run in the selected folder") {
    RunInfo info;
    info.id = "r1";
    info.prompt = "Title";
    info.workspace = "C:/work";
    info.status = RunStatus::done;
    info.runs = 1;
    const std::string detail = history_detail(info, "C:/work");
    CHECK_FALSE(has(detail, "message"));
    CHECK_FALSE(has(detail, "C:/work"));
    info.workspace = "C:/other";
    const std::string another = history_detail(info, "C:/work");
    CHECK_FALSE(has(another, "message"));
    CHECK(has(another, "C:/other"));
  }
  SUBCASE("history_detail with three runs, and with another folder") {
    RunInfo info;
    info.id = "r3";
    info.prompt = "Title";
    info.workspace = "C:/other";
    info.status = RunStatus::running;
    info.runs = 3;
    const std::string detail = history_detail(info, "C:/work");
    CHECK(has(detail, "3 messages"));
    CHECK(has(detail, "C:/other"));
    const std::string same = history_detail(info, "C:/other");
    CHECK(has(same, "3 messages"));
    CHECK_FALSE(has(same, "C:/other"));
  }
}

TEST_CASE("multi-root C1 history compares the set of folder paths and describes another workspace") {
  RunInfo info;
  info.id = "r1";
  info.workspace = "C:/w/app";
  info.status = RunStatus::done;
  info.folders = {{"app", "C:/w/app"}, {"server", "C:/w/server"}};
  const auto same = history_detail(info, "C:/w/server",
                                   {{"server", "C:/w/server"}, {"app", "C:/w/app"}});
  CHECK(same == "done");
  const auto different = history_detail(info, "C:/w/app",
                                        {{"app", "C:/w/app"}, {"docs", "C:/w/docs"}});
  CHECK(different == "done  app + server");
  info.runs = 3;
  CHECK(history_detail(info, "C:/w/server",
                       {{"server", "C:/w/server"}, {"app", "C:/w/app"}}) ==
        "done  3 messages");
  CHECK(history_detail(info, "C:/w/app",
                       {{"app", "C:/w/app"}, {"docs", "C:/w/docs"}}) ==
        "done  3 messages  app + server");
  info.runs = 1;
  info.folders.clear();
  CHECK(history_detail(info, "C:/w/server") == "done  C:/w/app");
  CHECK(history_detail(info, "C:/w/app") == "done");
}
