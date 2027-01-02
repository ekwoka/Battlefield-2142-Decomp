// Built with ARC (src/Main/CMakeLists.txt).
#include "DrawableProbe.h"

#import <AppKit/AppKit.h>
#import <QuartzCore/CAMetalLayer.h>
#include <SDL3/SDL.h>

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <mutex>
#include <thread>

namespace dice::hfe {

struct DrawableProbe::State {
	CAMetalLayer* layer = nil;
	std::mutex mutex;
	std::condition_variable changed;
	id<CAMetalDrawable> drawable = nil; // the worker's, never presented
	bool wanted = false;
	bool stop = false;
	std::thread worker;
};

DrawableProbe::DrawableProbe(SDL_Window* window)
{
	NSWindow* nswindow = (__bridge NSWindow*)SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_COCOA_WINDOW_POINTER, nullptr);
	CAMetalLayer* layer = nil;
	for (NSView* view in nswindow.contentView.subviews) { // SDL_Metal_CreateView's view (SDL_ClaimWindowForGPUDevice)
		if ([view.layer isKindOfClass:[CAMetalLayer class]]) {
			layer = (CAMetalLayer*)view.layer;
		}
	}
	if (!layer) {
		std::fprintf(stderr, "screen: no Metal layer; a frame waits for the screen\n");
		return;
	}
	m_state = std::make_unique<State>();
	m_state->layer = layer;
	State& s = *m_state;
	s.worker = std::thread([&s] {
		std::unique_lock lock(s.mutex);
		for (;;) {
			s.changed.wait(lock, [&s] { return s.stop || (s.wanted && !s.drawable); });
			if (s.stop) {
				return;
			}
			lock.unlock();
			id<CAMetalDrawable> next = nil;
			@autoreleasepool {
				next = [s.layer nextDrawable]; // nil after its 1 s timeout: asked again
			}
			lock.lock();
			s.drawable = next;
			s.changed.notify_all();
		}
	});
}

DrawableProbe::~DrawableProbe()
{
	if (!m_state) {
		return;
	}
	{
		std::lock_guard lock(m_state->mutex);
		m_state->stop = true;
	}
	m_state->changed.notify_all();
	m_state->worker.join(); // up to nextDrawable's 1 s timeout
}

bool DrawableProbe::ready(double seconds)
{
	if (!m_state) {
		return true;
	}
	State& s = *m_state;
	std::unique_lock lock(s.mutex);
	s.wanted = true;
	s.changed.notify_all();
	if (!s.changed.wait_for(lock, std::chrono::duration<double>(seconds), [&s] { return s.drawable != nil; })) {
		return false;
	}
	s.drawable = nil; // back to the layer's pool unpresented: SDL's acquire takes the next free one
	s.wanted = false;
	return true;
}

} // namespace dice::hfe
