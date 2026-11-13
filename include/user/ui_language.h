#pragma once

// Trusted display-session preference. Reads are bounded, allocation-free and
// perform no filesystem access; before authentication they return zh_CN.
int ui_language_snapshot();
