#include "virtual_monitor_size.h"

#include "../plank_arrangement.h"

#include <X11/extensions/Xrandr.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <memory>
#include <string>

namespace plank::display {
  namespace {
    bool x_error = false;

    int note_error(Display *, XErrorEvent *) {
      x_error = true;
      return 0;
    }

    double standard_diagonal(int short_edge) {
      constexpr std::array anchors {
        std::pair {1080, 24.0}, std::pair {1440, 27.0},
        std::pair {2160, 32.0}, std::pair {4320, 43.0},
      };
      for (std::size_t i = 1; i < anchors.size(); ++i) {
        const auto [high, high_inches] = anchors[i];
        const auto [low, low_inches] = anchors[i - 1];
        if (short_edge <= high) {
          const double fraction = static_cast<double>(std::max(short_edge, low) - low) / (high - low);
          return std::lerp(low_inches, high_inches, fraction);
        }
      }
      return anchors.back().second;
    }
  }

  std::pair<int, int> virtual_monitor_mm(int width, int height, int diagonal_tenths) {
    const double pixels = std::hypot(width, height);
    // Keep the height of the equivalent 16:9 panel for ultrawide and portrait layouts.
    const int short_edge = std::min(width, height);
    const double inches = diagonal_tenths == 0 ?
      std::min(100.0, standard_diagonal(short_edge) * pixels / (short_edge * std::hypot(16.0 / 9.0, 1.0))) :
      diagonal_tenths / 10.0;
    const double mm_per_pixel = inches * 25.4 / pixels;
    return {std::lround(width * mm_per_pixel), std::lround(height * mm_per_pixel)};
  }

  int update_virtual_monitor_sizes(std::span<const std::string_view> arguments, bool clear) {
    const std::size_t stride = clear ? 1 : 2;
    if (geteuid() == 0 || arguments.size() % stride != 0 || arguments.size() / stride > 4) return 2;
    std::unique_ptr<Display, decltype(&XCloseDisplay)> display {XOpenDisplay(nullptr), XCloseDisplay};
    if (!display) return 1;
    XSetErrorHandler(note_error);
    int major = 0, minor = 0;
    if (!XRRQueryVersion(display.get(), &major, &minor) || major < 1 || (major == 1 && minor < 5)) {
      return clear ? 0 : 1;
    }
    const Window root = DefaultRootWindow(display.get());
    std::unique_ptr<XRRScreenResources, decltype(&XRRFreeScreenResources)> resources {
      XRRGetScreenResourcesCurrent(display.get(), root), XRRFreeScreenResources};
    if (!resources) return 1;
    bool success = true;
    for (std::size_t i = 0; i < arguments.size(); i += stride) {
      const auto connector = arguments[i];
      if (connector.empty() || connector.size() > 32 ||
          connector.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789-") !=
            std::string_view::npos) return 2;
      const std::string label = "FERNWEH-size-" + std::string {connector};
      const Atom name = XInternAtom(display.get(), label.c_str(), clear ? True : False);
      if (name == None) continue;
      int count = 0;
      std::unique_ptr<XRRMonitorInfo, decltype(&XRRFreeMonitors)> monitors {
        XRRGetMonitors(display.get(), root, False, &count), XRRFreeMonitors};
      if (clear) {
        for (int index = 0; index < count; ++index) {
          const auto &monitor = monitors.get()[index];
          if (!monitor.automatic && monitor.name == name) XRRDeleteMonitor(display.get(), root, name);
        }
        continue;
      }
      int diagonal = 0;
      const auto value = arguments[i + 1];
      const auto [end, error] = std::from_chars(value.data(), value.data() + value.size(), diagonal);
      if (error != std::errc {} || end != value.data() + value.size() ||
          (diagonal != 0 && (diagonal < arrangement::minimum_diagonal_tenths ||
                             diagonal > arrangement::maximum_diagonal_tenths))) return 2;
      RROutput output = None;
      RRCrtc crtc = None;
      for (int index = 0; index < resources->noutput; ++index) {
        const RROutput candidate = resources->outputs[index];
        std::unique_ptr<XRROutputInfo, decltype(&XRRFreeOutputInfo)> info {
          XRRGetOutputInfo(display.get(), resources.get(), candidate), XRRFreeOutputInfo};
        if (info && std::string_view {info->name, static_cast<std::size_t>(info->nameLen)} == connector) {
          output = candidate;
          crtc = info->crtc;
          break;
        }
      }
      if (crtc == None) {
        success = false;
        continue;
      }
      bool occupied = false;
      for (int index = 0; index < count; ++index) {
        const auto &monitor = monitors.get()[index];
        if (monitor.automatic) continue;
        if (monitor.name == name) {
          XRRDeleteMonitor(display.get(), root, name);
        } else if (monitor.noutput > 0 &&
                   std::find(monitor.outputs, monitor.outputs + monitor.noutput, output) !=
                     monitor.outputs + monitor.noutput) {
          occupied = true;
        }
      }
      std::unique_ptr<XRRCrtcInfo, decltype(&XRRFreeCrtcInfo)> geometry {
        XRRGetCrtcInfo(display.get(), resources.get(), crtc), XRRFreeCrtcInfo};
      if (occupied || !geometry || geometry->width == 0 || geometry->height == 0) {
        success = false;
        continue;
      }
      const auto [width_mm, height_mm] = virtual_monitor_mm(geometry->width, geometry->height, diagonal);
      XRRMonitorInfo monitor {
        name, XRRGetOutputPrimary(display.get(), root) == output, False, 1,
        geometry->x, geometry->y, static_cast<int>(geometry->width), static_cast<int>(geometry->height),
        width_mm, height_mm, &output,
      };
      XRRSetMonitor(display.get(), root, &monitor);
    }
    XSync(display.get(), False);
    return success && !x_error ? 0 : 1;
  }
}
