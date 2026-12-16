-- Chaperone's screens and networking are C (src/main.c). This file only
-- lends it two things the C API doesn't have: the on-screen keyboard, and the
-- hint to use the crank.
import "CoreLibs/graphics"
import "CoreLibs/keyboard"
import "CoreLibs/ui"

local kb <const> = playdate.keyboard
local crank <const> = playdate.ui.crankIndicator
local field = nil   -- what the keyboard is typing into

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
	local bottom = chaperone.update(kb.isVisible(), field ~= nil and kb.text or nil)
	if bottom ~= nil then
		local _, y, _, height = crank:getBounds()
		crank:draw(0, bottom - y - height)
	end
end
