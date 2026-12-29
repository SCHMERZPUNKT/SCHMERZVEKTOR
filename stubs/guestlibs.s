@ Our own replacements for the guest's audio-server client library and its graphics, image and font libraries: exactly
@ the functions the guest imports, nothing else.
@ Every function is a trap into the host (svc with an immediate >= 0x100000; Linux system calls use svc #0).
@ jack_activate and the driver loop are real guest code, so the process callback runs on an ordinary guest thread
@ made by the guest's own pthread_create (correct TLS and stack). The loader fills sv_got_pthread_create.
@ Rebuild the blob with scripts/gen-stubs.sh after editing.
.arm
.text
.macro hle name, n
.globl \name
.type \name, %function
\name:
    svc #(0x100000 + \n)
    bx lr
.endm

hle jack_client_open,          0
hle jack_connect,              1
hle jack_deactivate,           2
hle jack_free,                 3
hle jack_get_client_name,      4
hle jack_get_ports,            5
hle jack_get_sample_rate,      6
hle jack_midi_clear_buffer,    7
hle jack_midi_event_get,       8
hle jack_midi_event_reserve,   9
hle jack_midi_get_event_count, 10
hle jack_on_shutdown,          11
hle jack_port_get_buffer,      12
hle jack_port_name,            13
hle jack_port_name_size,       14
hle jack_port_register,        15
hle jack_set_process_callback, 16
hle jack_set_xrun_callback,    17

@ ---- graphics, image, font: pure traps; the host side is src/sdl_hle.cpp
hle SDL_ClearError, 100
hle SDL_CreateRenderer, 101
hle SDL_CreateTexture, 102
hle SDL_CreateTextureFromSurface, 103
hle SDL_CreateWindow, 104
hle SDL_DestroyRenderer, 105
hle SDL_DestroyTexture, 106
hle SDL_DestroyWindow, 107
hle SDL_FreeSurface, 108
hle SDL_GetError, 109
hle SDL_GetRendererInfo, 110
hle SDL_GetRenderTarget, 111
hle SDL_GetTicks, 112
hle SDL_Init, 113
hle SDL_Quit, 114
hle SDL_RenderClear, 115
hle SDL_RenderCopy, 116
hle SDL_RenderDrawLine, 117
hle SDL_RenderDrawLinesF, 118
hle SDL_RenderDrawPoint, 119
hle SDL_RenderDrawPointF, 120
hle SDL_RenderDrawRect, 121
hle SDL_RenderFillRect, 122
hle SDL_RenderPresent, 123
hle SDL_SetHint, 124
hle SDL_SetRenderDrawBlendMode, 125
hle SDL_SetRenderDrawColor, 126
hle SDL_SetRenderTarget, 127
hle SDL_SetTextureAlphaMod, 128
hle SDL_SetTextureBlendMode, 129
hle SDL_SetTextureColorMod, 130
hle SDL_ShowCursor, 131
hle SDL_WarpMouseGlobal, 132
hle IMG_LoadTexture, 133
hle IMG_Quit, 134
hle TTF_Init, 135
hle TTF_OpenFont, 136
hle TTF_RenderText_Blended, 137

@ int jack_activate(client): the host says whether this is the first activation (r0 = 1); if so start the driver thread.
.globl jack_activate
.type jack_activate, %function
jack_activate:
    push {r4, lr}
    sub sp, sp, #8
    svc #(0x100000 + 18)
    cmp r0, #1
    bne 1f
    mov r0, sp                       @ pthread_t* (never read again: the thread is never joined)
    mov r1, #0
    adr r2, sv_driver_entry
    mov r3, #0
    adr r4, sv_got_pthread_create
    ldr r4, [r4]
    blx r4
    b 2f
1:  mov r0, #0
2:  add sp, sp, #8
    pop {r4, pc}

@ void* driver(void*): each iteration the host blocks here until a block is due, then hands back callback, argument, frames.
.type sv_driver_entry, %function
sv_driver_entry:
    push {r4, lr}
0:  svc #(0x100000 + 19)
    cmp r0, #0
    beq 9f
    mov r3, r0
    mov r0, r2
    blx r3
    b 0b
9:  mov r0, #0
    pop {r4, pc}

.balign 4
sv_got_pthread_create:
    .word 0
