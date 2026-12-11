-- Minimal busted-compatible runner for Path of Building's spec suite.
--
-- Runs upstream's spec/System/*_spec.lua with any Lua VM (our patched VM or
-- LuaJIT) without installing busted, so that results can be compared
-- test by test. It mirrors the parts of busted 2 the suite uses: describe/it,
-- setup/teardown, before_each/after_each, pending, finally, spy/stub, tag
-- exclusion and the luassert modifiers/predicates.
--
-- Usage (from upstream's src/ directory, like busted's .busted config):
--   <lua> ../web/tests/minibusted.lua ../spec/System/TestFoo_spec.lua ...
-- Output: one "PASS|FAIL|SKIP <file> :: <test name> [:: error]" line per
-- test, then a summary line. Exit code is 1 if any test failed.

package.path = "../runtime/lua/?.lua;../runtime/lua/?/init.lua;" .. package.path

local excludeTags = { builds = true }  -- as in upstream's .busted

local unpack = unpack or table.unpack
local realAssert = assert

-- {======================================================================
-- luassert subset
-- ======================================================================

local function fmt(v, depth)
	if type(v) == "string" then
		return string.format("%q", v)
	elseif type(v) == "table" and (depth or 0) < 2 then
		local parts, n = { }, 0
		for k, x in pairs(v) do
			n = n + 1
			if n > 8 then table.insert(parts, "...") break end
			table.insert(parts, "[" .. fmt(k, 2) .. "]=" .. fmt(x, (depth or 0) + 1))
		end
		return "{" .. table.concat(parts, ", ") .. "}"
	end
	return tostring(v)
end

local function deepEqual(a, b, seen)
	if a == b then return true end
	if type(a) ~= "table" or type(b) ~= "table" then return false end
	seen = seen or { }
	if seen[a] == b then return true end
	seen[a] = b
	for k, v in pairs(a) do
		if not deepEqual(v, b[k], seen) then return false end
	end
	for k in pairs(b) do
		if a[k] == nil then return false end
	end
	return true
end

local predicates = {
	equals = function(e, a) return e == a, "expected " .. fmt(e) .. ", got " .. fmt(a) end,
	same = function(e, a) return deepEqual(e, a), "expected same as " .. fmt(e) .. ", got " .. fmt(a) end,
	["true"] = function(a) return a == true, "expected true, got " .. fmt(a) end,
	["false"] = function(a) return a == false, "expected false, got " .. fmt(a) end,
	["nil"] = function(a) return a == nil, "expected nil, got " .. fmt(a) end,
	truthy = function(a) return not not a, "expected truthy, got " .. fmt(a) end,
	falsy = function(a) return not a, "expected falsy, got " .. fmt(a) end,
	matches = function(p, s, init, plain)
		return type(s) == "string" and s:find(p, init, plain) ~= nil, "expected " .. fmt(s) .. " to match " .. fmt(p)
	end,
	near = function(e, a, tol) return type(a) == "number" and math.abs(e - a) <= tol, "expected " .. fmt(e) .. " +/- " .. fmt(tol) .. ", got " .. fmt(a) end,
	error = function(fn, msg)
		local ok, err = pcall(fn)
		if ok then return false, "expected an error" end
		if msg ~= nil and err ~= msg then return false, "expected error " .. fmt(msg) .. ", got " .. fmt(err) end
		return true, "expected no error, got " .. fmt(err)
	end,
}
predicates.equal = predicates.equals
predicates.errors = predicates.error
predicates.match = predicates.matches
for _, t in ipairs({ "table", "number", "string", "function", "boolean", "userdata" }) do
	predicates[t] = function(a) return type(a) == t, "expected a " .. t .. ", got " .. fmt(a) end
end

local ignoredWords = { is = true, are = true, has = true, was = true, does = true, the = true, a = true, an = true, to = true, be = true }

-- Splits a luassert key such as "is_not_true" into its negation and the
-- predicate name ("true"); nil when the key holds modifiers only
local function parseKey(key, negated)
	local neg = negated
	local words = { }
	for word in key:gmatch("[^_]+") do
		word = word:lower()
		if word == "not" or word == "no" then
			neg = not neg
		elseif not ignoredWords[word] then
			table.insert(words, word)
		end
	end
	return neg, #words > 0 and table.concat(words, "_") or nil
end

local function checker(pred, neg)
	return function(...)
		local ok, msg = pred(...)
		if neg then
			ok = not ok
			msg = "(negated) " .. tostring(msg)
		end
		if not ok then
			error(msg, 2)
		end
		return ...
	end
end

-- Predicates on a spy or stub: assert.spy(s).was_called(n),
-- assert.spy(s).was_not_called(), assert.stub(s).was_called_with(...)
local spyPredicates = {
	called = function(s, n)
		if n == nil then
			return #s.calls > 0, "expected to be called, was called " .. #s.calls .. " time(s)"
		end
		return #s.calls == n, "expected to be called " .. n .. " time(s), was called " .. #s.calls .. " time(s)"
	end,
	called_with = function(s, ...)
		local args = { n = select("#", ...), ... }
		for _, call in ipairs(s.calls) do
			if call.n == args.n and deepEqual(call, args) then
				return true, "expected not to be called with " .. fmt(args)
			end
		end
		return false, "expected to be called with " .. fmt(args)
	end,
}
spyPredicates.called_at_least = function(s, n)
	return #s.calls >= n, "expected to be called at least " .. n .. " time(s), was called " .. #s.calls .. " time(s)"
end

local function makeSpyAssert(s, negated)
	return setmetatable({ }, {
		__index = function(_, key)
			local neg, name = parseKey(key, negated)
			if not name then
				return makeSpyAssert(s, neg)
			end
			local pred = spyPredicates[name]
			if not pred then
				error("minibusted: unsupported spy assertion '" .. key .. "'", 2)
			end
			local check = checker(pred, neg)
			return function(...) check(s, ...) end
		end,
	})
end

local function makeAssert(negated)
	return setmetatable({ }, {
		__call = function(_, ...) return realAssert(...) end,
		__index = function(_, key)
			local neg, name = parseKey(key, negated)
			if not name then
				return makeAssert(neg)
			end
			if name == "spy" or name == "stub" then
				return function(s) return makeSpyAssert(s, neg) end
			end
			local pred = predicates[name]
			if not pred then
				error("minibusted: unsupported assertion '" .. key .. "'", 2)
			end
			return checker(pred, neg)
		end,
	})
end

assert = makeAssert(false)

-- A callable that records its calls (with the arguments, n = their count)
-- and passes them to fn
local function newSpy(fn)
	local s = { calls = { } }
	function s:clear()
		self.calls = { }
		return self
	end
	return setmetatable(s, {
		__call = function(self, ...)
			table.insert(self.calls, { n = select("#", ...), ... })
			if fn then
				return fn(...)
			end
		end,
	})
end

-- Replaces obj[name] with a spy that calls through to impl; revert() puts
-- back the original
local function wrap(obj, name, impl)
	local orig = obj[name]
	local s = newSpy(impl or orig)
	obj[name] = s
	function s:revert()
		obj[name] = orig
	end
	return s
end

spy = {
	new = newSpy,
	on = function(obj, name) return wrap(obj, name) end,
	is_spy = function(v) return type(v) == "table" and type(v.calls) == "table" end,
}
setmetatable(spy, { __call = function(_, fn) return newSpy(fn) end })

-- A spy that does nothing in place of obj[name] (or runs impl)
local function newStub(obj, name, impl)
	return wrap(obj, name, impl or function() end)
end
stub = setmetatable({ new = newStub }, {
	__call = function(_, ...) return newStub(...) end,
})

-- }======================================================================

-- {======================================================================
-- describe/it
-- ======================================================================

local current  -- block being defined

local function newBlock(name, parent)
	return { name = name, parent = parent, children = { }, setup = { }, teardown = { }, before = { }, after = { } }
end

local function hasExcludedTag(name)
	for tag in name:gmatch("#([%w_%-]+)") do
		if excludeTags[tag] then return true end
	end
	return false
end

function describe(name, fn)
	local block = newBlock(name, current)
	table.insert(current.children, { kind = "describe", block = block })
	local prev = current
	current = block
	fn()
	current = prev
end

function it(name, fn)
	table.insert(current.children, { kind = "it", name = name, fn = fn })
end

function pending(name)
	table.insert(current.children, { kind = "pending", name = name })
end

function setup(fn) table.insert(current.setup, fn) end
function teardown(fn) table.insert(current.teardown, fn) end
function before_each(fn) table.insert(current.before, fn) end
function after_each(fn) table.insert(current.after, fn) end
-- Cleanup for the running test, run when it ends, passed or failed
local finalizers
function finally(fn)
	if not finalizers then
		error("minibusted: finally() outside of a test", 2)
	end
	table.insert(finalizers, fn)
end
lazy_setup, strict_setup = setup, setup
lazy_teardown, strict_teardown = teardown, teardown

local counts = { PASS = 0, FAIL = 0, SKIP = 0 }
local fileName

local function report(status, name, err)
	counts[status] = counts[status] + 1
	local line = status .. " " .. fileName .. " :: " .. name
	if err then
		line = line .. " :: " .. tostring(err):gsub("\n.*", "")
	end
	print(line)
end

local function traceback(err)
	return debug.traceback(tostring(err), 2)
end

local function runHooks(list)
	for _, fn in ipairs(list) do
		local ok, err = xpcall(fn, traceback)
		if not ok then return err end
	end
end

local function chain(block, field, outerFirst)
	local blocks = { }
	while block do
		table.insert(blocks, outerFirst and 1 or #blocks + 1, block)
		block = block.parent
	end
	local list = { }
	for _, b in ipairs(blocks) do
		for _, fn in ipairs(b[field]) do
			table.insert(list, fn)
		end
	end
	return list
end

local function fullName(block, name)
	local parts = { name }
	while block and block.name do
		table.insert(parts, 1, block.name)
		block = block.parent
	end
	return table.concat(parts, " ")
end

local function runBlock(block, excluded)
	excluded = excluded or (block.name and hasExcludedTag(block.name))
	local setupErr = not excluded and runHooks(block.setup)
	for _, child in ipairs(block.children) do
		if child.kind == "describe" then
			runBlock(child.block, excluded)
		else
			local name = fullName(block, child.name)
			if excluded or child.kind == "pending" or hasExcludedTag(child.name) then
				report("SKIP", name)
			elseif setupErr then
				report("FAIL", name, setupErr)
			else
				local err = runHooks(chain(block, "before", true))
				if not err then
					finalizers = { }
					local ok, e = xpcall(child.fn, traceback)
					if not ok then err = e end
					local list = finalizers
					finalizers = nil
					for i = #list, 1, -1 do
						local fok, fe = xpcall(list[i], traceback)
						if not fok then err = err or fe end
					end
				end
				local afterErr = runHooks(chain(block, "after", false))
				err = err or afterErr
				report(err and "FAIL" or "PASS", name, err)
			end
		end
	end
	if not excluded then
		runHooks(block.teardown)
	end
end

-- }======================================================================

-- busted's helper (see .busted). Main.lua reads arg[1] as an import link,
-- so hide our arguments from it.
local specFiles = { unpack(arg) }
for i = #arg, 1, -1 do arg[i] = nil end
-- The browser host's LoadModule switches helpers it recognises to native
-- code once a module has run (luaL_pobnative); do the same with the Lua
-- LoadModule of _SimpleGraphic.def.lua. POBWEB_NATIVE=0 turns it off.
local native = os.getenv("POBWEB_NATIVE") ~= "0" and debug.getregistry()["pobweb.native"]
local l_dofile = dofile
function dofile(name, ...)
	if name ~= "_SimpleGraphic.def.lua" or not native then
		return l_dofile(name, ...)
	end
	l_dofile(name, ...)
	local function after(...)
		native()
		return ...
	end
	local loadModule, pLoadModule = LoadModule, PLoadModule
	function LoadModule(...) return after(loadModule(...)) end
	function PLoadModule(...) return after(pLoadModule(...)) end
end
dofile("HeadlessWrapper.lua")

local function snapshot(t)
	local s = { }
	for k, v in pairs(t) do s[k] = v end
	return s
end

local function restore(t, s)
	for k in pairs(t) do
		if s[k] == nil then t[k] = nil end
	end
	for k, v in pairs(s) do t[k] = v end
end

for _, path in ipairs(specFiles) do
	fileName = path:match("[^/\\]+$")
	-- like busted's default per-file insulation
	local globals, loaded = snapshot(_G), snapshot(package.loaded)
	local root = newBlock(nil, nil)
	current = root
	local chunk, err = loadfile(path)
	if chunk then
		local ok, e = xpcall(chunk, traceback)
		if not ok then err = e end
	end
	if err then
		report("FAIL", "<load>", err)
	else
		runBlock(root)
	end
	restore(_G, globals)
	restore(package.loaded, loaded)
end

print(string.format("SUMMARY pass=%d fail=%d skip=%d", counts.PASS, counts.FAIL, counts.SKIP))
os.exit(counts.FAIL == 0 and 0 or 1)
