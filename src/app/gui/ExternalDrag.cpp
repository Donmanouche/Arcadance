#include "gui/ExternalDrag.hpp"

#include <SDL3/SDL.h>

#include <cstring>
#include <string>

#if defined(ARCADANCE_WAYLAND)
#include <unistd.h>
#include <wayland-client.h>
#endif
#if defined(ARCADANCE_X11)
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#endif

namespace {

// A file as text/uri-list: file:// and its path, the bytes that are not
// plain characters percent-encoded, then CR LF.
std::string uriList(const std::filesystem::path& file) {
    static constexpr char kHex[] = "0123456789ABCDEF";
    std::string out = "file://";
    for (const unsigned char c : file.string()) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || std::strchr("/-_.~", c)) {
            out += static_cast<char>(c);
        } else {
            out += '%';
            out += kHex[c >> 4];
            out += kHex[c & 15];
        }
    }
    return out + "\r\n";
}

}  // namespace

struct ExternalDrag::Impl {
    SDL_Window* window = nullptr;
    std::string uri;
    bool active = false;
    virtual ~Impl() = default;
    virtual bool begin() = 0;
    virtual void poll() {}
};

#if defined(ARCADANCE_WAYLAND)
namespace {

// Wayland: a data source offered as text/uri-list, dragged from the window
// with the serial of the button press that holds it (our own wl_pointer, on
// a queue of our own beside SDL's, sees the same presses).
struct WaylandDrag final : ExternalDrag::Impl {
    wl_display* display = nullptr;
    wl_surface* surface = nullptr;
    wl_event_queue* queue = nullptr;
    wl_display* wrapper = nullptr;
    wl_registry* registry = nullptr;
    wl_seat* seat = nullptr;
    wl_data_device_manager* manager = nullptr;
    std::uint32_t managerVersion = 0;
    wl_data_device* device = nullptr;
    wl_pointer* pointer = nullptr;
    wl_data_source* source = nullptr;
    std::uint32_t pressSerial = 0;
    bool pressed = false;

    explicit WaylandDrag(SDL_Window* w) {
        window = w;
        const SDL_PropertiesID props = SDL_GetWindowProperties(w);
        display = static_cast<wl_display*>(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr));
        surface = static_cast<wl_surface*>(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr));
        if (!display || !surface)
            return;
        queue = wl_display_create_queue(display);
        wrapper = static_cast<wl_display*>(wl_proxy_create_wrapper(display));
        wl_proxy_set_queue(reinterpret_cast<wl_proxy*>(wrapper), queue);
        registry = wl_display_get_registry(wrapper);
        static const wl_registry_listener kRegistry = {
            [](void* data, wl_registry* r, std::uint32_t name, const char* interface, std::uint32_t version) {
                auto* self = static_cast<WaylandDrag*>(data);
                if (!self->seat && std::strcmp(interface, wl_seat_interface.name) == 0)
                    self->seat = static_cast<wl_seat*>(wl_registry_bind(r, name, &wl_seat_interface, std::min(version, 5u)));
                else if (!self->manager && std::strcmp(interface, wl_data_device_manager_interface.name) == 0) {
                    self->managerVersion = std::min(version, 3u);
                    self->manager = static_cast<wl_data_device_manager*>(wl_registry_bind(r, name, &wl_data_device_manager_interface, self->managerVersion));
                }
            },
            [](void*, wl_registry*, std::uint32_t) {}};
        wl_registry_add_listener(registry, &kRegistry, this);
        wl_display_roundtrip_queue(display, queue);
        if (!seat || !manager)
            return;
        pointer = wl_seat_get_pointer(seat);
        static wl_pointer_listener pointerListener{};  // (later versions' events are never sent: version 5)
        pointerListener.enter = [](void*, wl_pointer*, std::uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t) {};
        pointerListener.leave = [](void*, wl_pointer*, std::uint32_t, wl_surface*) {};
        pointerListener.motion = [](void*, wl_pointer*, std::uint32_t, wl_fixed_t, wl_fixed_t) {};
        pointerListener.button = [](void* data, wl_pointer*, std::uint32_t serial, std::uint32_t, std::uint32_t, std::uint32_t state) {
            auto* self = static_cast<WaylandDrag*>(data);
            self->pressed = state == WL_POINTER_BUTTON_STATE_PRESSED;
            if (self->pressed)
                self->pressSerial = serial;
        };
        pointerListener.axis = [](void*, wl_pointer*, std::uint32_t, std::uint32_t, wl_fixed_t) {};
        pointerListener.frame = [](void*, wl_pointer*) {};
        pointerListener.axis_source = [](void*, wl_pointer*, std::uint32_t) {};
        pointerListener.axis_stop = [](void*, wl_pointer*, std::uint32_t, std::uint32_t) {};
        pointerListener.axis_discrete = [](void*, wl_pointer*, std::uint32_t, std::int32_t) {};
        wl_pointer_add_listener(pointer, &pointerListener, this);
        device = wl_data_device_manager_get_data_device(manager, seat);
        // What others offer (a drag over us, the clipboard): not ours to read; their offers let go.
        static wl_data_device_listener deviceListener{};
        deviceListener.data_offer = [](void*, wl_data_device*, wl_data_offer*) {};
        deviceListener.enter = [](void*, wl_data_device*, std::uint32_t, wl_surface*, wl_fixed_t, wl_fixed_t, wl_data_offer* offer) {
            if (offer)
                wl_data_offer_destroy(offer);
        };
        deviceListener.leave = [](void*, wl_data_device*) {};
        deviceListener.motion = [](void*, wl_data_device*, std::uint32_t, wl_fixed_t, wl_fixed_t) {};
        deviceListener.drop = [](void*, wl_data_device*) {};
        deviceListener.selection = [](void*, wl_data_device*, wl_data_offer* offer) {
            if (offer)
                wl_data_offer_destroy(offer);
        };
        wl_data_device_add_listener(device, &deviceListener, this);
        wl_display_roundtrip_queue(display, queue);
    }

    ~WaylandDrag() override {
        if (source)
            wl_data_source_destroy(source);
        if (device)
            wl_data_device_destroy(device);
        if (pointer)
            wl_pointer_destroy(pointer);
        if (manager)
            wl_data_device_manager_destroy(manager);
        if (seat)
            wl_seat_destroy(seat);
        if (registry)
            wl_registry_destroy(registry);
        if (wrapper)
            wl_proxy_wrapper_destroy(wrapper);
        if (queue)
            wl_event_queue_destroy(queue);
    }

    void end() {
        if (source)
            wl_data_source_destroy(source);
        source = nullptr;
        active = false;
    }

    bool begin() override {
        if (!device)
            return false;
        wl_display_dispatch_queue_pending(display, queue);  // the press's serial
        if (!pressed || pressSerial == 0)
            return false;
        end();
        source = wl_data_device_manager_create_data_source(manager);
        static wl_data_source_listener sourceListener{};
        sourceListener.target = [](void*, wl_data_source*, const char*) {};
        sourceListener.send = [](void* data, wl_data_source*, const char*, std::int32_t fd) {
            const std::string& text = static_cast<WaylandDrag*>(data)->uri;
            std::size_t done = 0;
            while (done < text.size()) {
                const ssize_t n = write(fd, text.data() + done, text.size() - done);
                if (n <= 0)
                    break;
                done += static_cast<std::size_t>(n);
            }
            close(fd);
        };
        sourceListener.cancelled = [](void* data, wl_data_source*) { static_cast<WaylandDrag*>(data)->end(); };
        sourceListener.dnd_drop_performed = [](void*, wl_data_source*) {};
        sourceListener.dnd_finished = [](void* data, wl_data_source*) { static_cast<WaylandDrag*>(data)->end(); };
        sourceListener.action = [](void*, wl_data_source*, std::uint32_t) {};
        wl_data_source_add_listener(source, &sourceListener, this);
        wl_data_source_offer(source, "text/uri-list");
        if (managerVersion >= 3)
            wl_data_source_set_actions(source, WL_DATA_DEVICE_MANAGER_DND_ACTION_COPY);
        wl_data_device_start_drag(device, source, surface, nullptr, pressSerial);
        wl_display_flush(display);
        active = true;
        return true;
    }

    void poll() override {
        if (!queue)
            return;
        wl_display_dispatch_queue_pending(display, queue);  // (SDL reads the socket into it)
        wl_display_flush(display);
    }
};

}  // namespace
#endif

#if defined(ARCADANCE_X11)
namespace {

// X11: XDND 5 by hand. The window owns XdndSelection; the window under the
// pointer that is XdndAware gets Enter, Position as the pointer moves, then
// Drop when the button is let go (Leave if it refused); it asks for the
// selection as text/uri-list, then says Finished. Its messages come through
// SDL's X11 event hook.
struct X11Drag final : ExternalDrag::Impl {
    Display* dpy = nullptr;
    Window win = 0;
    Atom aware = 0, selection = 0, enter = 0, position = 0, status = 0, leave = 0, drop = 0, finished = 0, copy = 0, uriListAtom = 0, targets = 0;
    Window target = 0;
    int targetVersion = 5;
    bool accepted = false, dropped = false;
    Uint64 droppedAt = 0;

    explicit X11Drag(SDL_Window* w) {
        window = w;
        const SDL_PropertiesID props = SDL_GetWindowProperties(w);
        dpy = static_cast<Display*>(SDL_GetPointerProperty(props, SDL_PROP_WINDOW_X11_DISPLAY_POINTER, nullptr));
        win = static_cast<Window>(SDL_GetNumberProperty(props, SDL_PROP_WINDOW_X11_WINDOW_NUMBER, 0));
        if (!dpy || !win)
            return;
        aware = XInternAtom(dpy, "XdndAware", False);
        selection = XInternAtom(dpy, "XdndSelection", False);
        enter = XInternAtom(dpy, "XdndEnter", False);
        position = XInternAtom(dpy, "XdndPosition", False);
        status = XInternAtom(dpy, "XdndStatus", False);
        leave = XInternAtom(dpy, "XdndLeave", False);
        drop = XInternAtom(dpy, "XdndDrop", False);
        finished = XInternAtom(dpy, "XdndFinished", False);
        copy = XInternAtom(dpy, "XdndActionCopy", False);
        uriListAtom = XInternAtom(dpy, "text/uri-list", False);
        targets = XInternAtom(dpy, "TARGETS", False);
        SDL_SetX11EventHook(
            [](void* data, XEvent* e) { return static_cast<X11Drag*>(data)->event(*e); }, this);
    }

    ~X11Drag() override {
        if (dpy)
            SDL_SetX11EventHook(nullptr, nullptr);
    }

    void send(Window to, Atom type, long l1, long l2, long l3, long l4) {
        XEvent e{};
        e.xclient.type = ClientMessage;
        e.xclient.display = dpy;
        e.xclient.window = to;
        e.xclient.message_type = type;
        e.xclient.format = 32;
        e.xclient.data.l[0] = static_cast<long>(win);
        e.xclient.data.l[1] = l1;
        e.xclient.data.l[2] = l2;
        e.xclient.data.l[3] = l3;
        e.xclient.data.l[4] = l4;
        XSendEvent(dpy, to, False, NoEventMask, &e);
    }

    // The XdndAware window under the pointer, from the root down (0: none, or ours).
    Window awareAt(int& version) {
        Window root = DefaultRootWindow(dpy), w = root;
        for (int depth = 0; depth < 16; ++depth) {
            Window r = 0, child = 0;
            int rx, ry, wx, wy;
            unsigned mask;
            if (!XQueryPointer(dpy, w, &r, &child, &rx, &ry, &wx, &wy, &mask) || !child)
                return 0;
            w = child;
            Atom type = 0;
            int format = 0;
            unsigned long count = 0, after = 0;
            unsigned char* value = nullptr;
            if (XGetWindowProperty(dpy, w, aware, 0, 1, False, AnyPropertyType, &type, &format, &count, &after, &value) == Success && value) {
                version = static_cast<int>(*reinterpret_cast<unsigned long*>(value));
                XFree(value);
                return w == win ? 0 : w;
            }
            if (value)
                XFree(value);
        }
        return 0;
    }

    bool event(XEvent& e) {  // false: ours, SDL does not see it
        if (!active)
            return true;
        if (e.type == ClientMessage && e.xclient.message_type == status && static_cast<Window>(e.xclient.data.l[0]) == target) {
            accepted = (e.xclient.data.l[1] & 1) != 0;
            return false;
        }
        if (e.type == ClientMessage && e.xclient.message_type == finished) {
            active = false;
            return false;
        }
        if (e.type == SelectionRequest && e.xselectionrequest.selection == selection) {
            const XSelectionRequestEvent& r = e.xselectionrequest;
            XEvent reply{};
            reply.xselection.type = SelectionNotify;
            reply.xselection.display = dpy;
            reply.xselection.requestor = r.requestor;
            reply.xselection.selection = r.selection;
            reply.xselection.target = r.target;
            reply.xselection.time = r.time;
            reply.xselection.property = None;
            if (r.target == uriListAtom) {
                XChangeProperty(dpy, r.requestor, r.property, uriListAtom, 8, PropModeReplace,
                                reinterpret_cast<const unsigned char*>(uri.data()), static_cast<int>(uri.size()));
                reply.xselection.property = r.property;
            } else if (r.target == targets) {
                const Atom offered[] = {uriListAtom, targets};
                XChangeProperty(dpy, r.requestor, r.property, XA_ATOM, 32, PropModeReplace, reinterpret_cast<const unsigned char*>(offered), 2);
                reply.xselection.property = r.property;
            }
            XSendEvent(dpy, r.requestor, False, NoEventMask, &reply);
            XFlush(dpy);
            return false;
        }
        return true;
    }

    bool begin() override {
        if (!dpy)
            return false;
        Window r = 0, child = 0;
        int rx, ry, wx, wy;
        unsigned mask = 0;
        XQueryPointer(dpy, DefaultRootWindow(dpy), &r, &child, &rx, &ry, &wx, &wy, &mask);
        if (!(mask & Button1Mask))
            return false;
        XSetSelectionOwner(dpy, selection, win, CurrentTime);
        target = 0;
        accepted = dropped = false;
        active = true;
        return true;
    }

    void poll() override {
        if (!active || !dpy)
            return;
        if (dropped) {  // waiting for Finished; not forever
            if (SDL_GetTicks() - droppedAt > 3000)
                active = false;
            return;
        }
        Window r = 0, child = 0;
        int rx = 0, ry = 0, wx, wy;
        unsigned mask = 0;
        XQueryPointer(dpy, DefaultRootWindow(dpy), &r, &child, &rx, &ry, &wx, &wy, &mask);
        const long where = (static_cast<long>(rx) << 16) | (ry & 0xFFFF);  // root coordinates, as Position wants them
        int version = 5;
        const Window under = awareAt(version);
        if (under != target) {
            if (target)
                send(target, leave, 0, 0, 0, 0);
            target = under;
            targetVersion = std::min(version, 5);
            accepted = false;
            if (target)
                send(target, enter, static_cast<long>(targetVersion) << 24, static_cast<long>(uriListAtom), 0, 0);
        }
        if (!(mask & Button1Mask)) {  // let go: dropped there, or nowhere
            if (target && accepted) {
                send(target, drop, 0, CurrentTime, 0, 0);
                dropped = true;
                droppedAt = SDL_GetTicks();
            } else {
                if (target)
                    send(target, leave, 0, 0, 0, 0);
                active = false;
            }
        } else if (target) {
            send(target, position, 0, where, CurrentTime, static_cast<long>(copy));
        }
        XFlush(dpy);
    }
};

}  // namespace
#endif

ExternalDrag::ExternalDrag(SDL_Window* window) {
    const char* driver = SDL_GetCurrentVideoDriver();
    const std::string name = driver ? driver : "";
#if defined(ARCADANCE_WAYLAND)
    if (name == "wayland")
        impl_ = std::make_unique<WaylandDrag>(window);
#endif
#if defined(ARCADANCE_X11)
    if (name == "x11")
        impl_ = std::make_unique<X11Drag>(window);
#endif
    (void)window;
}

ExternalDrag::~ExternalDrag() = default;

bool ExternalDrag::begin(const std::filesystem::path& file) {
    if (!impl_)
        return false;
    impl_->uri = uriList(file);
    return impl_->begin();
}

bool ExternalDrag::poll() {
    if (!impl_)
        return false;
    impl_->poll();
    return impl_->active;
}

bool ExternalDrag::active() const { return impl_ && impl_->active; }
