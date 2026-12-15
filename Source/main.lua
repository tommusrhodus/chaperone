-- Chaperone's screens and networking are C (src/main.c). This file only
-- lends it the on-screen keyboard, which the C API doesn't have.
import "CoreLibs/keyboard"

local kb <const> = playdate.keyboard
local field = nil   -- which setup field the keyboard is editing

kb.textChangedCallback = function()
	chaperone.stir()
end

kb.keyboardWillHideCallback = function(ok)
	if field ~= nil then
		chaperone.setText(field, ok and kb.text or nil)
		field = nil
	end
end

function playdate.update()
	local wanted, text = chaperone.wantsText()
	if wanted ~= nil and not kb.isVisible() then
		field = wanted
		kb.show(text)
	end
	chaperone.update(kb.isVisible(), field ~= nil and kb.text or nil)
end
