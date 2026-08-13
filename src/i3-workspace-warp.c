// SPDX-License-Identifier: GPL-3.0-only

#define _GNU_SOURCE

#include <X11/Xlib.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/XTest.h>

#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define APP_NAME "i3-workspace-warp"
#define APP_VERSION "1.0.0"

typedef struct {
    char *name;
    int x;
    int y;
    int w;
    int h;
} Monitor;

static void print_usage(FILE *stream)
{
    fprintf(stream,
            "Usage: %s left|right\n"
            "       %s --help\n"
            "       %s --version\n\n"
            "Move the current i3 workspace to the neighboring X11 output,\n"
            "move focus with it, and warp the mouse pointer to the destination.\n\n"
            "Navigation wraps around at the leftmost and rightmost outputs.\n",
            APP_NAME,
            APP_NAME,
            APP_NAME);
}

static void free_monitors(Monitor *monitors, int count)
{
    if (!monitors)
        return;

    for (int i = 0; i < count; i++)
        free(monitors[i].name);

    free(monitors);
}

/*
 * force_refresh == 0:
 *   Fast path. Read the current RandR state without forcing a hardware poll.
 *
 * force_refresh == 1:
 *   Slow path. Perform a full RandR refresh.
 */
static int load_monitors(Display *display,
                         Window root,
                         Monitor **out,
                         int *out_count,
                         int force_refresh)
{
    XRRScreenResources *resources;

    if (force_refresh)
        resources = XRRGetScreenResources(display, root);
    else
        resources = XRRGetScreenResourcesCurrent(display, root);

    if (!resources)
        return -1;

    Monitor *monitors = calloc((size_t)resources->noutput, sizeof(*monitors));

    if (!monitors) {
        XRRFreeScreenResources(resources);
        return -1;
    }

    int count = 0;

    for (int i = 0; i < resources->noutput; i++) {
        XRROutputInfo *output =
            XRRGetOutputInfo(display, resources, resources->outputs[i]);

        if (!output)
            continue;

        if (output->connection == RR_Connected && output->crtc != None) {
            XRRCrtcInfo *crtc =
                XRRGetCrtcInfo(display, resources, output->crtc);

            if (crtc && crtc->width > 0 && crtc->height > 0) {
                monitors[count].name = strndup(output->name, output->nameLen);
                monitors[count].x = crtc->x;
                monitors[count].y = crtc->y;
                monitors[count].w = (int)crtc->width;
                monitors[count].h = (int)crtc->height;

                if (!monitors[count].name) {
                    XRRFreeCrtcInfo(crtc);
                    XRRFreeOutputInfo(output);
                    free_monitors(monitors, count);
                    XRRFreeScreenResources(resources);
                    return -1;
                }

                count++;
            }

            if (crtc)
                XRRFreeCrtcInfo(crtc);
        }

        XRRFreeOutputInfo(output);
    }

    XRRFreeScreenResources(resources);

    if (count == 0) {
        free(monitors);
        return -1;
    }

    *out = monitors;
    *out_count = count;

    return 0;
}

static int pointer_inside_monitor(const Monitor *monitor, int px, int py)
{
    return px >= monitor->x &&
           px < monitor->x + monitor->w &&
           py >= monitor->y &&
           py < monitor->y + monitor->h;
}

static int pointer_inside_any_monitor(const Monitor *monitors,
                                      int count,
                                      int px,
                                      int py)
{
    for (int i = 0; i < count; i++) {
        if (pointer_inside_monitor(&monitors[i], px, py))
            return 1;
    }

    return 0;
}

static long long point_rect_distance_squared(int px,
                                             int py,
                                             const Monitor *monitor)
{
    long long dx = 0;
    long long dy = 0;

    if (px < monitor->x) {
        dx = (long long)monitor->x - px;
    } else if (px >= monitor->x + monitor->w) {
        dx = (long long)px - (monitor->x + monitor->w - 1);
    }

    if (py < monitor->y) {
        dy = (long long)monitor->y - py;
    } else if (py >= monitor->y + monitor->h) {
        dy = (long long)py - (monitor->y + monitor->h - 1);
    }

    return dx * dx + dy * dy;
}

/*
 * Determine the source monitor from the absolute pointer position.
 *
 * If the pointer happens to be outside every active monitor rectangle after
 * a DPMS/layout transition, fall back to the geometrically nearest monitor
 * instead of relying on i3's focused-output state.
 */
static int find_source(const Monitor *monitors,
                       int count,
                       int px,
                       int py)
{
    for (int i = 0; i < count; i++) {
        if (pointer_inside_monitor(&monitors[i], px, py))
            return i;
    }

    long long best_distance = LLONG_MAX;
    int best_index = -1;

    for (int i = 0; i < count; i++) {
        long long distance =
            point_rect_distance_squared(px, py, &monitors[i]);

        if (distance < best_distance) {
            best_distance = distance;
            best_index = i;
        }
    }

    return best_index;
}

static long long monitor_center_x2(const Monitor *monitor)
{
    /* Center multiplied by two to avoid floating-point arithmetic. */
    return 2LL * monitor->x + monitor->w;
}

static long long monitor_center_y2(const Monitor *monitor)
{
    return 2LL * monitor->y + monitor->h;
}

/*
 * Find the nearest monitor in the requested horizontal direction.
 *
 * If there is no monitor in that direction, wrap around:
 *
 *   right from the rightmost monitor -> leftmost monitor
 *   left  from the leftmost monitor  -> rightmost monitor
 *
 * This gives predictable cyclic navigation for setups with three or more
 * monitors while preserving normal nearest-neighbor behavior elsewhere.
 */
static int find_neighbor(const Monitor *monitors,
                         int count,
                         int source,
                         const char *direction)
{
    if (source < 0 || source >= count || count < 2)
        return -1;

    const long long source_x = monitor_center_x2(&monitors[source]);
    const long long source_y = monitor_center_y2(&monitors[source]);

    long long best_score = LLONG_MAX;
    int best_index = -1;

    /* First try normal directional navigation. */
    for (int i = 0; i < count; i++) {
        if (i == source)
            continue;

        const long long target_x = monitor_center_x2(&monitors[i]);
        const long long target_y = monitor_center_y2(&monitors[i]);
        const long long dx = target_x - source_x;
        const long long dy = target_y - source_y;

        if (!strcmp(direction, "right")) {
            if (dx <= 0)
                continue;
        } else {
            if (dx >= 0)
                continue;
        }

        /* Prefer horizontal proximity and penalize vertical displacement. */
        const long long score = dx * dx + 4LL * dy * dy;

        if (score < best_score) {
            best_score = score;
            best_index = i;
        }
    }

    if (best_index >= 0)
        return best_index;

    /* No monitor exists in that direction: wrap to the opposite edge. */
    long long best_edge_x =
        !strcmp(direction, "right") ? LLONG_MAX : LLONG_MIN;
    long long best_vertical_distance = LLONG_MAX;

    best_index = -1;

    for (int i = 0; i < count; i++) {
        if (i == source)
            continue;

        const long long target_x = monitor_center_x2(&monitors[i]);
        const long long target_y = monitor_center_y2(&monitors[i]);
        const long long vertical_distance = llabs(target_y - source_y);
        int better_edge = 0;

        if (!strcmp(direction, "right")) {
            if (target_x < best_edge_x)
                better_edge = 1;
        } else {
            if (target_x > best_edge_x)
                better_edge = 1;
        }

        if (better_edge) {
            best_edge_x = target_x;
            best_vertical_distance = vertical_distance;
            best_index = i;
            continue;
        }

        if (target_x == best_edge_x &&
            vertical_distance < best_vertical_distance) {
            best_vertical_distance = vertical_distance;
            best_index = i;
        }
    }

    return best_index;
}

static char *i3_quote(const char *string)
{
    size_t length = 3;

    for (const char *p = string; *p; p++) {
        length++;

        if (*p == '"' || *p == '\\')
            length++;
    }

    char *quoted = malloc(length);

    if (!quoted)
        return NULL;

    char *out = quoted;

    *out++ = '"';

    for (const char *p = string; *p; p++) {
        if (*p == '"' || *p == '\\')
            *out++ = '\\';

        *out++ = *p;
    }

    *out++ = '"';
    *out = '\0';

    return quoted;
}

static int run_i3(const char *command)
{
    pid_t pid = fork();

    if (pid < 0)
        return -1;

    if (pid == 0) {
        int null_fd = open("/dev/null", O_WRONLY);

        if (null_fd >= 0) {
            dup2(null_fd, STDOUT_FILENO);
            dup2(null_fd, STDERR_FILENO);

            if (null_fd > STDERR_FILENO)
                close(null_fd);
        }

        execlp("i3-msg", "i3-msg", command, (char *)NULL);
        _exit(127);
    }

    int status;

    if (waitpid(pid, &status, 0) < 0)
        return -1;

    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0)
        return -1;

    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && (!strcmp(argv[1], "--help") || !strcmp(argv[1], "-h"))) {
        print_usage(stdout);
        return 0;
    }

    if (argc == 2 &&
        (!strcmp(argv[1], "--version") || !strcmp(argv[1], "-V"))) {
        printf("%s %s\n", APP_NAME, APP_VERSION);
        return 0;
    }

    if (argc != 2 ||
        (strcmp(argv[1], "left") && strcmp(argv[1], "right"))) {
        print_usage(stderr);
        return 2;
    }

    Display *display = XOpenDisplay(NULL);

    if (!display) {
        fprintf(stderr, "Error: unable to open the X display.\n");
        return 1;
    }

    const int screen = DefaultScreen(display);
    const Window root = RootWindow(display, screen);

    /* XTEST is used for the final absolute pointer warp. */
    int event_base;
    int error_base;
    int major_version;
    int minor_version;

    if (!XTestQueryExtension(display,
                             &event_base,
                             &error_base,
                             &major_version,
                             &minor_version)) {
        fprintf(stderr, "Error: the XTEST extension is unavailable.\n");
        XCloseDisplay(display);
        return 1;
    }

    Monitor *monitors = NULL;
    int monitor_count = 0;

    /* Fast path: use current RandR state without forcing a hardware poll. */
    if (load_monitors(display, root, &monitors, &monitor_count, 0) < 0) {
        /* Slow fallback: force a full RandR refresh only if needed. */
        if (load_monitors(display, root, &monitors, &monitor_count, 1) < 0) {
            fprintf(stderr, "Error: unable to read active RandR outputs.\n");
            XCloseDisplay(display);
            return 1;
        }
    }

    Window root_return;
    Window child_return;
    int pointer_x;
    int pointer_y;
    int window_x;
    int window_y;
    unsigned int pointer_mask;

    if (!XQueryPointer(display,
                       root,
                       &root_return,
                       &child_return,
                       &pointer_x,
                       &pointer_y,
                       &window_x,
                       &window_y,
                       &pointer_mask)) {
        fprintf(stderr, "Error: XQueryPointer failed.\n");
        free_monitors(monitors, monitor_count);
        XCloseDisplay(display);
        return 1;
    }

    /*
     * If the fast RandR geometry no longer contains the pointer, refresh it.
     * This is the DPMS/hotplug recovery path and is intentionally not used on
     * every invocation, keeping normal key presses fast.
     */
    if (!pointer_inside_any_monitor(monitors,
                                    monitor_count,
                                    pointer_x,
                                    pointer_y)) {
        free_monitors(monitors, monitor_count);
        monitors = NULL;
        monitor_count = 0;

        if (load_monitors(display, root, &monitors, &monitor_count, 1) < 0) {
            fprintf(stderr, "Error: unable to refresh RandR outputs.\n");
            XCloseDisplay(display);
            return 1;
        }

        if (!XQueryPointer(display,
                           root,
                           &root_return,
                           &child_return,
                           &pointer_x,
                           &pointer_y,
                           &window_x,
                           &window_y,
                           &pointer_mask)) {
            fprintf(stderr,
                    "Error: XQueryPointer failed after RandR refresh.\n");
            free_monitors(monitors, monitor_count);
            XCloseDisplay(display);
            return 1;
        }
    }

    const int source =
        find_source(monitors, monitor_count, pointer_x, pointer_y);

    if (source < 0) {
        free_monitors(monitors, monitor_count);
        XCloseDisplay(display);
        return 0;
    }

    const int destination =
        find_neighbor(monitors, monitor_count, source, argv[1]);

    if (destination < 0) {
        free_monitors(monitors, monitor_count);
        XCloseDisplay(display);
        return 0;
    }

    char *source_name = strdup(monitors[source].name);
    char *destination_name = strdup(monitors[destination].name);
    const int destination_x = monitors[destination].x;
    const int destination_y = monitors[destination].y;
    const int destination_width = monitors[destination].w;
    const int destination_height = monitors[destination].h;

    if (!source_name || !destination_name) {
        fprintf(stderr, "Error: out of memory.\n");
        free(source_name);
        free(destination_name);
        free_monitors(monitors, monitor_count);
        XCloseDisplay(display);
        return 1;
    }

    free_monitors(monitors, monitor_count);
    monitors = NULL;
    monitor_count = 0;

    char *quoted_source = i3_quote(source_name);
    char *quoted_destination = i3_quote(destination_name);

    if (!quoted_source || !quoted_destination) {
        fprintf(stderr, "Error: out of memory.\n");
        free(quoted_source);
        free(quoted_destination);
        free(source_name);
        free(destination_name);
        XCloseDisplay(display);
        return 1;
    }

    const size_t command_length =
        strlen(quoted_source) + strlen(quoted_destination) * 2 + 128;
    char *command = malloc(command_length);

    if (!command) {
        fprintf(stderr, "Error: out of memory.\n");
        free(quoted_source);
        free(quoted_destination);
        free(source_name);
        free(destination_name);
        XCloseDisplay(display);
        return 1;
    }

    /*
     * Synchronize i3 with the monitor determined from the physical pointer
     * position, move the workspace to the exact RandR output, then focus that
     * same output. Avoiding a second directional i3 command prevents double
     * jumps on layouts with three or more monitors.
     */
    snprintf(command,
             command_length,
             "focus output %s; "
             "move workspace to output %s; "
             "focus output %s",
             quoted_source,
             quoted_destination,
             quoted_destination);

    if (run_i3(command) < 0) {
        fprintf(stderr, "Error: i3-msg failed.\n");
        free(command);
        free(quoted_source);
        free(quoted_destination);
        free(source_name);
        free(destination_name);
        XCloseDisplay(display);
        return 1;
    }

    /* Move the pointer to the center of the destination output. */
    const int center_x = destination_x + destination_width / 2;
    const int center_y = destination_y + destination_height / 2;

    if (!XTestFakeMotionEvent(display,
                              screen,
                              center_x,
                              center_y,
                              CurrentTime)) {
        fprintf(stderr, "Error: XTestFakeMotionEvent failed.\n");
    }

    /* Flush without forcing an extra blocking round trip to the X server. */
    XFlush(display);

    free(command);
    free(quoted_source);
    free(quoted_destination);
    free(source_name);
    free(destination_name);

    XCloseDisplay(display);
    return 0;
}
