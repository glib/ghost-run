#pragma once

#include <KXmlGuiWindow>

namespace ghostrun {

/// The main window. Empty for now: the pages arrive in steps 9–15 of
/// decision 0010.
class MainWindow : public KXmlGuiWindow {
    Q_OBJECT

public:
    explicit MainWindow(QWidget *parent = nullptr);
};

} // namespace ghostrun
