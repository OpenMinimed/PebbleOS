/* SPDX-FileCopyrightText: 2026 Pal Marci */
/* SPDX-License-Identifier: Apache-2.0 */

// Stand-ins for pebble/services/voice when CONFIG_MINIMED_STUB_VOICE
// leaves them out. Dictation fails the way it does on a board without a microphone: the session
// never starts, and the dictation window reports DictationSessionStatusFailureInternalError.

#include <stddef.h>
#include <stdint.h>

#include <pebble/services/voice/voice.h>

#include <pbl/kernel/syscall.h>

void voice_init(void) {
}

void voice_kill_app_session(PebbleTask task) {
}

PBL_SYSCALL(VoiceSessionId, sys_voice_start_dictation,
            (VAL, VoiceEndpointSessionType, session_type)) {
  return VOICE_SESSION_ID_INVALID;
}

PBL_SYSCALL(void, sys_voice_stop_dictation, (VAL, VoiceSessionId, session_id)) {
}

PBL_SYSCALL(void, sys_voice_cancel_dictation, (VAL, VoiceSessionId, session_id)) {
}
