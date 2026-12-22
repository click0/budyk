watch("e", { when = function() return true end, action = exec({"/bin/true"}) })
exec({"/bin/echo", "file scope"})
