#pragma once
static inline void wakeup_source_add(struct wakeup_source *ws) { (void)ws; }
static inline void wakeup_source_remove(struct wakeup_source *ws) { (void)ws; }
static inline void __pm_stay_awake(struct wakeup_source *ws) { (void)ws; }
static inline void __pm_relax(struct wakeup_source *ws) { (void)ws; }
static inline void __pm_wakeup_event(struct wakeup_source *ws, unsigned int msec) { (void)ws; (void)msec; }
static inline void wakeup_source_prepare(struct wakeup_source *ws, const char *name) { (void)ws; (void)name; }
static inline void wakeup_source_drop(struct wakeup_source *ws) { (void)ws; }
