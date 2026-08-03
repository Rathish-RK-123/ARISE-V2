#pragma once
#include "arise/core/error.hpp"
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <vector>

namespace arise {

template<class Event> 
class EventBus final {
    using Callback = std::function<void(Event const&)>;
    
    struct State {
        std::mutex mutex;
        std::size_t next{};
        std::map<std::size_t, Callback> callbacks;
    };

public:
    class Subscription {
    public:
        Subscription() = default;
        Subscription(Subscription const&) = delete;
        Subscription(Subscription&&) = default;
        Subscription& operator=(Subscription&&) = default;
        ~Subscription() { reset(); }
        
        void reset() {
            if (auto s = state_.lock()) {
                std::scoped_lock l(s->mutex);
                s->callbacks.erase(id_);
            }
            state_.reset();
        }

    private:
        friend class EventBus;
        Subscription(std::weak_ptr<State> s, std::size_t id) : state_(std::move(s)), id_(id) {}
        std::weak_ptr<State> state_;
        std::size_t id_{};
    };

    EventBus() : state_(std::make_shared<State>()) {}

    Subscription subscribe(Callback callback) {
        if (!callback) throw Error(ErrorCode::invalid_argument, "event callback is required");
        std::scoped_lock l(state_->mutex);
        auto id = ++state_->next;
        state_->callbacks.emplace(id, std::move(callback));
        return {state_, id};
    }

    void publish(Event const& event) const {
        std::vector<Callback> copy;
        {
            std::scoped_lock l(state_->mutex);
            for (auto const& [id, callback] : state_->callbacks) {
                static_cast<void>(id);
                copy.push_back(callback);
            }
        }
        for (auto const& callback : copy) {
            callback(event);
        }
    }

private:
    std::shared_ptr<State> state_;
};

} // namespace arise
