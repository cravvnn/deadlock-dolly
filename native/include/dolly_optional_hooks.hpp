#pragma once

namespace dolly {
template <class Hooks> bool install_optional_pair(Hooks& hooks) {
    if (!hooks.create(0))
        return false;
    if (!hooks.create(1)) {
        hooks.remove(0);
        return false;
    }
    if (!hooks.queue_enable(0) || !hooks.queue_enable(1)) {
        hooks.queue_disable(0);
        hooks.queue_disable(1);
        hooks.remove(0);
        hooks.remove(1);
        return false;
    }
    if (!hooks.apply()) {
        hooks.queue_disable(0);
        hooks.queue_disable(1);
        hooks.disable(0);
        hooks.disable(1);
        return false;
    }
    return true;
}
}
