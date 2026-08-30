#![allow(dead_code)]

use core::ffi::{c_char, c_int, c_void};

pub const XJ380_LANGUAGE_ZH_CN: c_int = 0;
pub const XJ380_LANGUAGE_EN_US: c_int = 1;

#[repr(C)]
struct UserInfo {
    name: [c_char; 64],
    user_type: c_int,
}

#[repr(C)]
struct JsonObjectEntry {
    key: *mut c_char,
    value: *mut JsonValue,
    next: *mut JsonObjectEntry,
}

#[repr(C)]
union JsonValueData {
    bool_value: c_int,
    number_value: f64,
    string_value: *mut c_char,
    array_value: *mut JsonValue,
    object_value: *mut JsonObjectEntry,
}

#[repr(C)]
struct JsonValue {
    value_type: c_int,
    data: JsonValueData,
    next: *mut JsonValue,
}

#[repr(C)]
struct JsonDocument {
    root: *mut JsonValue,
}

unsafe extern "C" {
    fn xapi_GetCurrentUser(user_info: *mut UserInfo);
    fn open(path: *const c_char, flags: c_int, ...) -> c_int;
    fn read(fd: c_int, buffer: *mut c_void, length: usize) -> isize;
    fn close(fd: c_int) -> c_int;
    fn xapi_parseJson(json_text: *const c_char, document: *mut JsonDocument) -> c_int;
    fn xapi_freeJsonDocument(document: *mut JsonDocument);
    fn xapi_jsonObjectGet(object: *const JsonValue, key: *const c_char) -> *mut JsonValue;
}

pub fn normalize_language(language: c_int) -> c_int {
    if language == XJ380_LANGUAGE_EN_US {
        XJ380_LANGUAGE_EN_US
    } else {
        XJ380_LANGUAGE_ZH_CN
    }
}

fn clear(buf: &mut [u8]) {
    let mut i = 0usize;
    while i < buf.len() {
        buf[i] = 0;
        i += 1;
    }
}

fn append_bytes(dst: &mut [u8], pos: &mut usize, src: &[u8]) {
    let mut i = 0usize;
    while *pos + 1 < dst.len() && i < src.len() && src[i] != 0 {
        dst[*pos] = src[i];
        *pos += 1;
        i += 1;
    }
    if *pos < dst.len() {
        dst[*pos] = 0;
    }
}

fn append_user_name(dst: &mut [u8], pos: &mut usize, name: &[c_char; 64]) {
    let mut i = 0usize;
    while *pos + 1 < dst.len() && i < name.len() {
        let ch = name[i] as u8;
        if ch == 0 {
            break;
        }
        dst[*pos] = ch;
        *pos += 1;
        i += 1;
    }
    if *pos < dst.len() {
        dst[*pos] = 0;
    }
}

pub fn current_user_base_path(out: &mut [u8], fallback: &[u8]) -> bool {
    let mut user = UserInfo {
        name: [0; 64],
        user_type: 0,
    };
    unsafe {
        xapi_GetCurrentUser(&mut user);
    }
    if user.name[0] == 0 {
        clear(out);
        let mut pos = 0usize;
        append_bytes(out, &mut pos, fallback);
        return false;
    }

    clear(out);
    let mut pos = 0usize;
    append_bytes(out, &mut pos, b"/users/");
    append_user_name(out, &mut pos, &user.name);
    true
}

fn settings_path(out: &mut [u8]) -> bool {
    if !current_user_base_path(out, b"") {
        return false;
    }

    let mut pos = 0usize;
    while pos < out.len() && out[pos] != 0 {
        pos += 1;
    }
    append_bytes(out, &mut pos, b"/settings.json");
    true
}

pub fn read_language() -> c_int {
    let mut language = XJ380_LANGUAGE_ZH_CN;
    let mut path = [0u8; 256];
    if !settings_path(&mut path) {
        return language;
    }

    unsafe {
        let fd = open(path.as_ptr() as *const c_char, 0);
        if fd < 0 {
            return language;
        }

        let mut json_text = [0u8; 65536];
        let mut length = 0usize;
        while length < 65535 {
            let got = read(fd, json_text[length..].as_mut_ptr() as *mut c_void, 65535 - length);
            if got <= 0 {
                break;
            }
            length += got as usize;
        }
        if length > 0 {
            json_text[length] = 0;
            let mut document = JsonDocument { root: core::ptr::null_mut() };
            if xapi_parseJson(json_text.as_ptr() as *const c_char, &mut document) == 0
                && !document.root.is_null()
                && (*document.root).value_type == 5
            {
                let key = b"language\0";
                let value = xapi_jsonObjectGet(document.root, key.as_ptr() as *const c_char);
                if !value.is_null() && (*value).value_type == 2 {
                    language = (*value).data.number_value as c_int;
                }
            }
            xapi_freeJsonDocument(&mut document);
        }

        close(fd);
    }

    normalize_language(language)
}

pub fn tr_bytes_lang(language: c_int, zh_cn: &'static [u8], en_us: &'static [u8]) -> &'static [u8] {
    if normalize_language(language) == XJ380_LANGUAGE_EN_US {
        en_us
    } else {
        zh_cn
    }
}

pub fn tr_cstr_lang(language: c_int, zh_cn: *const c_char, en_us: *const c_char) -> *mut c_char {
    if normalize_language(language) == XJ380_LANGUAGE_EN_US {
        en_us as *mut c_char
    } else {
        zh_cn as *mut c_char
    }
}
