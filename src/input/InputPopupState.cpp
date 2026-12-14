#include "InputPopupState.hpp"

bool Input::SInputPopupState::visible() const {
    return mapped && focused;
}

bool Input::SInputPopupState::visibleOnMonitor(const CBox& monitorBox) const {
    return visible() && !box.empty() && box.overlaps(monitorBox);
}
