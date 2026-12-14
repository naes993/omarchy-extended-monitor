#pragma once
#include <epoxy/egl.h>
#include <epoxy/gl.h>
#include <SDL3/SDL.h>
#include <libavutil/hwcontext_vaapi.h>
#include <drm_fourcc.h>
#include "pointer.hpp"
#include "present.hpp"

class Surface {
    SDL_Window *window = nullptr;
    SDL_GLContext gl = nullptr;
    GLuint program = 0, vao = 0, textures[3] = {};
    int width = 0, height = 0;
    Frame current, previous;
    static GLuint compile(GLenum type, const char *src) {
        GLuint s = glCreateShader(type);
        glShaderSource(s, 1, &src, nullptr);
        glCompileShader(s);
        GLint ok = 0;
        glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char log[2048] = {};
            glGetShaderInfoLog(s, sizeof(log), nullptr, log);
            throw std::runtime_error(log);
        }
        return s;
    }
    static void sdl(bool ok) {
        if (!ok)
            throw std::runtime_error(SDL_GetError());
    }
    GLint uniform(const char *name) { return glGetUniformLocation(program, name); }
    void tile(int x, int y, int w, int h, int mode) {
        glViewport(x, height - y - h, w, h);
        glUniform1i(uniform("mode"), mode);
        glDrawArrays(GL_TRIANGLES, 0, 3);
    }

  public:
    Presentation timing;
    float sharpness = 0.22f;
    Surface() {
        SDL_SetAppMetadata("Extended Monitor", "0.1.0", "local.omarchy.ExtendedMonitor");
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, "wayland");
        SDL_SetHint(SDL_HINT_VIDEO_WAYLAND_ALLOW_LIBDECOR, "0");
        SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
        sdl(SDL_Init(SDL_INIT_VIDEO));
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
        SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
        SDL_GL_SetAttribute(SDL_GL_ALPHA_SIZE, 0);
        SDL_GL_SetAttribute(SDL_GL_DEPTH_SIZE, 0);
        SDL_GL_SetAttribute(SDL_GL_STENCIL_SIZE, 0);
        window =
            SDL_CreateWindow("Extended Monitor", 1280, 720,
                             SDL_WINDOW_OPENGL | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_HIGH_PIXEL_DENSITY);
        sdl(window != nullptr);
        gl = SDL_GL_CreateContext(window);
        sdl(gl != nullptr);
        SDL_GL_SetSwapInterval(0);
        SDL_HideCursor();
        SDL_DisableScreenSaver();
        auto props = SDL_GetWindowProperties(window);
        auto display = (wl_display *)SDL_GetPointerProperty(
            props, SDL_PROP_WINDOW_WAYLAND_DISPLAY_POINTER, nullptr);
        auto surface = (wl_surface *)SDL_GetPointerProperty(
            props, SDL_PROP_WINDOW_WAYLAND_SURFACE_POINTER, nullptr);
        if (!surface || !display)
            throw std::runtime_error("Wayland not available");
        timing.bind(display, surface);
        const char *vs = R"(#version 300 es
        out highp vec2 uv;
        void main(){
            vec2 p=vec2((gl_VertexID<<1)&2,gl_VertexID&2);
            uv=vec2(p.x,1.0-p.y);
            gl_Position=vec4(2.0*p-1.0,0.0,1.0);
        })";
        // Mac ScreenCaptureKit sends limited-range BT.709 NV12. Sharpen luma
        // only, with a local range bound to keep edges legible without halos.
        const char *fs = R"(#version 300 es
        precision highp float;
        in highp vec2 uv;
        uniform sampler2D Y, UV, cursorImage;
        uniform int mode;
        uniform float amount;
        out vec4 color;
        void main(){
            if(mode==1){color=texture(cursorImage,uv);return;}
            float y=texture(Y,uv).r;
            if(amount>0.0){
                vec2 stepUV=1.0/vec2(textureSize(Y,0));
                float l=texture(Y,uv-vec2(stepUV.x,0)).r;
                float r=texture(Y,uv+vec2(stepUV.x,0)).r;
                float t=texture(Y,uv-vec2(0,stepUV.y)).r;
                float b=texture(Y,uv+vec2(0,stepUV.y)).r;
                float lo=min(y,min(min(l,r),min(t,b)));
                float hi=max(y,max(max(l,r),max(t,b)));
                y=clamp(y+amount*(y-(l+r+t+b)*0.25),lo,hi);
            }
            vec2 c=(texture(UV,uv).rg-vec2(128.0/255.0))*(255.0/224.0);
            float lum=(y-16.0/255.0)*(255.0/219.0);
            color=vec4(lum+1.5748*c.y,lum-0.187324*c.x-0.468124*c.y,lum+1.8556*c.x,1.0);
        })";
        program = glCreateProgram();
        for (auto s : {compile(GL_VERTEX_SHADER, vs), compile(GL_FRAGMENT_SHADER, fs)}) {
            glAttachShader(program, s);
            glDeleteShader(s);
        }
        glLinkProgram(program);
        GLint linked;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked)
            throw std::runtime_error("Monitor shader link failed");
        glUseProgram(program);
        glGenVertexArrays(1, &vao);
        glBindVertexArray(vao);
        glUniform1i(uniform("Y"), 0);
        glUniform1i(uniform("UV"), 1);
        glUniform1i(uniform("cursorImage"), 2);
        glGenTextures(3, textures);
        for (int i = 0; i < 3; i++) {
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        }
        uint32_t empty = 0;
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &empty);
        std::cerr << "Renderer " << glGetString(GL_RENDERER) << " on " << SDL_GetCurrentVideoDriver()
                  << "\n";
    }
    void upload(const Frame &frame) {
        auto hw = (AVHWFramesContext *)frame->hw_frames_ctx->data;
        auto va = (AVVAAPIDeviceContext *)hw->device_ctx->hwctx;
        if (vaSyncSurface(va->display, (VASurfaceID)(uintptr_t)frame->data[3]) != VA_STATUS_SUCCESS)
            throw std::runtime_error("VA-API sync failed");
        auto dst = newFrame();
        dst->format = AV_PIX_FMT_DRM_PRIME;
        if (av_hwframe_map(dst.get(), frame.get(), AV_HWFRAME_MAP_READ | AV_HWFRAME_MAP_DIRECT) < 0)
            throw std::runtime_error("VA-API export failed");
        auto drm = reinterpret_cast<AVDRMFrameDescriptor *>(dst->data[0]);
        if (drm->nb_layers != 2 || drm->layers[0].format != DRM_FORMAT_R8 ||
            drm->layers[1].format != DRM_FORMAT_GR88)
            throw std::runtime_error("Expected separate NV12 planes");
        EGLDisplay display = eglGetCurrentDisplay();
        for (int i = 0; i < 2; i++) {
            auto &layer = drm->layers[i];
            auto &plane = layer.planes[0];
            auto &obj = drm->objects[plane.object_index];
            EGLint attribs[] = {EGL_WIDTH,
                                frame->width >> i,
                                EGL_HEIGHT,
                                frame->height >> i,
                                EGL_LINUX_DRM_FOURCC_EXT,
                                (int)layer.format,
                                EGL_DMA_BUF_PLANE0_FD_EXT,
                                obj.fd,
                                EGL_DMA_BUF_PLANE0_OFFSET_EXT,
                                (int)plane.offset,
                                EGL_DMA_BUF_PLANE0_PITCH_EXT,
                                (int)plane.pitch,
                                EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT,
                                (int)obj.format_modifier,
                                EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT,
                                (int)(obj.format_modifier >> 32),
                                EGL_NONE};
            if (obj.format_modifier == DRM_FORMAT_MOD_INVALID)
                attribs[12] = EGL_NONE;
            EGLImageKHR im =
                eglCreateImageKHR(display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attribs);
            if (im == EGL_NO_IMAGE_KHR)
                throw std::runtime_error("DMA-BUF import error " + std::to_string(eglGetError()));
            glActiveTexture(GL_TEXTURE0 + i);
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, im);
            eglDestroyImageKHR(display, im);
            if (glGetError() != GL_NO_ERROR)
                throw std::runtime_error("EGL texture import failed");
        }
        previous = std::move(current);
        current = frame;
    }
    bool draw(Pointer &ptr, bool usePointer, Clock::time_point frameTime) {
        if (!current)
            return false;
        int oldWidth = width, oldHeight = height;
        SDL_GetWindowSizeInPixels(window, &width, &height);
        if (width < 1 || height < 1)
            return false;
        if (width != oldWidth || height != oldHeight)
            std::cerr << "Wayland surface " << width << "x" << height << "\n";
        glDisable(GL_BLEND);
        glUniform1f(uniform("amount"), sharpness);
        tile(0, 0, width, height, 0);
        if (usePointer && ptr.newShape) {
            glActiveTexture(GL_TEXTURE2);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, ptr.w, ptr.h, 0, GL_RGBA, GL_UNSIGNED_BYTE,
                         ptr.glyph.data());
            ptr.newShape = false;
        }
        if (usePointer && ptr.healthy() && ptr.x >= 0 && ptr.y >= 0) {
            glEnable(GL_BLEND);
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            double k = width / 5120.0;
            tile(lround(ptr.x * width / 65535.0 - ptr.hx * k),
                 lround(ptr.y * height / 65535.0 - ptr.hy * k), lround(ptr.w * k), lround(ptr.h * k), 1);
        }
        timing.watch(frameTime, usePointer && ptr.changed ? ptr.arrived : Clock::time_point{});
        ptr.changed = false;
        ptr.arrived = {};
        sdl(SDL_GL_SwapWindow(window));
        return true;
    }
    ~Surface() {
        timing.reset();
        glFinish();
        glDeleteTextures(3, textures);
        glDeleteProgram(program);
        SDL_GL_DestroyContext(gl);
        SDL_DestroyWindow(window);
        SDL_EnableScreenSaver();
        SDL_Quit();
    }
};
