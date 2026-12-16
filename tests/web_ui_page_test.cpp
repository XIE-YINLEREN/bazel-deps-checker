#include <gtest/gtest.h>
#include <string>

#include "runtime/WebServer.h"

TEST(WebUiPageTest, ExposesTaskHistoryPanelAndWorkspaceActionClasses) {
    const std::string html = WebServer::BuildUiPage();
    EXPECT_NE(html.find("id=\"task-history-panel\""), std::string::npos);
    EXPECT_NE(html.find("getElementById('task-history-panel')"), std::string::npos);
    EXPECT_NE(html.find("favorite-workspace-button"), std::string::npos);
    EXPECT_NE(html.find("recent-workspace-button"), std::string::npos);
}
