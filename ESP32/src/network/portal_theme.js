(() => {
    let activeBackground;
    let activeTokens = [];

    function luminance(rgb) {
        const [r, g, b] = rgb.map(byte => {
            const channel = byte / 255;
            return channel <= .04045 ? channel / 12.92 : ((channel + .055) / 1.055) ** 2.4;
        });
        return .2126 * r + .7152 * g + .0722 * b;
    }

    function contrast(first, second) {
        const [a, b] = [luminance(first), luminance(second)];
        return (Math.max(a, b) + .05) / (Math.min(a, b) + .05);
    }

    function mixColor(from, toward, weight) {
        return from.map((channel, index) => Math.round(channel + (toward[index] - channel) * weight));
    }

    function readableInk(surface, tint, weight) {
        const white = [255, 255, 255];
        const black = [0, 0, 0];
        const neutral = contrast(surface, black) >= contrast(surface, white) ? black : white;
        const tinted = mixColor(neutral, tint, weight);
        // Оттенок текста сохраняется при достаточном контрасте WCAG.
        return contrast(surface, tinted) >= 4.5 ? tinted : neutral;
    }

    function apply(background) {
        if (!Number.isInteger(background) || background < 0 || background > 0xffffff)
            background = undefined;
        if (background === activeBackground) return;
        activeBackground = background;
        const root = document.documentElement;
        if (background === undefined) {
            for (const token of activeTokens)
                root.style.removeProperty(token);
            activeTokens = [];
            delete root.dataset.deviceTheme;
            return;
        }

        const page = [background >> 16, (background >> 8) & 255, background & 255];
        const neutral = readableInk(page, page, 0);
        const shade = weight => mixColor(page, neutral, weight);
        const ink = (surface, weight = .08) => readableInk(surface, page, weight);
        const card = shade(.08);
        const field = shade(.12);
        const action = shade(.31);
        const hover = shade(.39);
        const inactive = shade(.17);
        const line = shade(.58);
        const controlLine = [line, shade(.72), shade(.86), neutral].find(color =>
            contrast(color, page) >= 3 && contrast(color, card) >= 3) ?? neutral;
        const focus = ink(page, .16);
        const errorTint = mixColor(page, [240, 79, 91], .72);
        const successTint = mixColor(page, [55, 190, 122], .65);
        const warningTint = mixColor(page, [236, 151, 59], .65);
        const colors = {
            page, ink: ink(page), 'page-muted': ink(page, .24),
            'page-accent': readableInk(page, successTint, .28), 'page-error': readableInk(page, errorTint, .28),
            card, 'card-ink': ink(card), 'card-muted': ink(card, .24),
            field, 'field-ink': ink(field), 'field-muted': ink(field, .24),
            action, 'action-ink': ink(action), 'action-muted': ink(action, .24), hover, 'hover-ink': ink(hover),
            inactive, 'inactive-ink': ink(inactive, .24), line, 'control-line': controlLine,
            accent: ink(field, .23), focus, 'focus-edge': ink(focus, 0),
            success: readableInk(card, successTint, .28), error: readableInk(card, errorTint, .28),
            warning: readableInk(card, warningTint, .28)
        };
        activeTokens = Object.keys(colors).map(name => '--' + name);
        for (const [name, rgb] of Object.entries(colors))
            root.style.setProperty('--' + name, 'rgb(' + rgb.join(', ') + ')');
        root.dataset.deviceTheme = neutral[0] === 0 ? 'light' : 'dark';
    }

    window.PetBoxTheme = {apply};
})();
