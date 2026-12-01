// Wasteland Wardrobe - thin Scaleform helper layer on top of CommonLibF4 (same as LooksMenu Search / SPECIAL Perk Chart)
// (GPL-3.0-or-later, see LICENSE)
#pragma once

#include "common.h"

#include <Scaleform/G/GFx_ASMovieRootBase.h>
#include <Scaleform/G/GFx_FunctionHandler.h>
#include <Scaleform/G/GFx_Movie.h>
#include <Scaleform/G/GFx_Value.h>

#include <initializer_list>
#include <string>

namespace ww::gfx
{
	using MovieView = Scaleform::GFx::Movie;
	using MovieRoot = Scaleform::GFx::ASMovieRootBase;

	inline MovieRoot * Root(MovieView * view) { return view ? view->asMovieRoot.get() : nullptr; }

	// Same layout as Scaleform::GFx::Value; object calls check IsObject() first and fail quietly.
	class Value : public Scaleform::GFx::Value
	{
	public:
		using Scaleform::GFx::Value::Value;
		using Scaleform::GFx::Value::operator=;
		Value() noexcept = default;
		Value(const Scaleform::GFx::Value & a_rhs) : Scaleform::GFx::Value(a_rhs) {}

		bool Ok() const noexcept { return IsObject(); }
		bool Get(const char * name, Scaleform::GFx::Value * out) const { return IsObject() && Scaleform::GFx::Value::GetMember(name, out); }
		bool Set(const char * name, const Scaleform::GFx::Value & v) { return IsObject() && Scaleform::GFx::Value::SetMember(name, v); }
		bool Call(const char * name, Scaleform::GFx::Value * result, const Scaleform::GFx::Value * args, std::size_t n)
		{
			return IsObject() && Scaleform::GFx::Value::Invoke(name, result, args, n);
		}
	};
	static_assert(sizeof(Value) == sizeof(Scaleform::GFx::Value));

	inline double Num(const Scaleform::GFx::Value & v, double def = 0.0)
	{
		using T = Scaleform::GFx::Value::ValueType;
		switch (v.GetType()) {
		case T::kNumber:
			return v.GetNumber();
		case T::kInt:
			return v.GetInt();
		case T::kUInt:
			return v.GetUInt();
		case T::kBoolean:
			return v.GetBoolean() ? 1.0 : 0.0;
		default:
			return def;
		}
	}

	inline double GetNum(const Value & o, const char * k, double def = 0.0)
	{
		Value v;
		return o.Get(k, &v) ? Num(v, def) : def;
	}

	inline std::string GetStr(const Value & o, const char * k)
	{
		Value v;
		if (o.Get(k, &v) && v.IsString()) {
			const char * s = v.GetString();
			return s ? s : "";
		}
		return "";
	}

	inline void SetNum(Value & o, const char * k, double d) { o.Set(k, Value(d)); }
	inline void SetBool(Value & o, const char * k, bool b) { o.Set(k, Value(b)); }
	inline void SetStr(MovieRoot * r, Value & o, const char * k, const std::string & s)
	{
		if (!r)
			return;
		Value v;
		r->CreateString(&v, s.c_str());
		o.Set(k, v);
	}

	inline void Call0(Value & o, const char * fn, Value * res = nullptr) { o.Call(fn, res, nullptr, 0); }
	inline void Call1(Value & o, const char * fn, const Scaleform::GFx::Value & a, Value * res = nullptr) { o.Call(fn, res, &a, 1); }
	inline void CallN(Value & o, const char * fn, std::initializer_list<double> nums)
	{
		Value args[8];
		std::size_t n = 0;
		for (double d : nums) {
			if (n >= 8)
				break;
			args[n++] = Value(d);
		}
		o.Call(fn, nullptr, args, n);
	}

	inline bool GetVar(MovieView * view, const char * path, Value * out)
	{
		return view && Root(view) && Root(view)->GetVariable(out, path) && !out->IsUndefined() && out->GetType() != Scaleform::GFx::Value::ValueType::kNull;
	}

	inline void AddListener(MovieRoot * r, Value & target, const char * type, const Value & fn)
	{
		if (!r || !target.IsObject())
			return;
		Value args[2];
		r->CreateString(&args[0], type);
		args[1] = fn;
		target.Call("addEventListener", nullptr, args, 2);
	}

	inline void Box(Value & clip, double x, double y, double w, double h, std::uint32_t fill, double fillAlpha, double lineAlpha, std::uint32_t line = 0xFFFFFF)
	{
		Value g;
		if (!clip.Get("graphics", &g))
			return;
		if (lineAlpha > 0)
			CallN(g, "lineStyle", { 1.0, static_cast<double>(line), lineAlpha });
		else
			Call0(g, "lineStyle");
		CallN(g, "beginFill", { static_cast<double>(fill), fillAlpha });
		CallN(g, "drawRect", { x, y, w, h });
		Call0(g, "endFill");
	}

	inline void Clear(Value & clip)
	{
		Value g;
		if (clip.Get("graphics", &g))
			Call0(g, "clear");
	}

	// Function handlers: one shared object per type (they keep no state), never freed (the movie holds references)
	class Handler : public Scaleform::GFx::FunctionHandler
	{
	public:
		virtual void Run(MovieView * movie, Value * args, std::uint32_t n) = 0;
		void Call(const Params & p) override { Run(p.movie, static_cast<Value *>(p.args), p.argCount); }
	};

	template <class T>
	void MakeFunction(Value * out, MovieRoot * root)
	{
		static T * s_handler = new T();
		if (root)
			root->CreateFunction(out, s_handler);
	}

	// Number of UTF-16 code units (Flash string indices) in a UTF-8 string
	inline std::size_t Utf16Length(const std::string & s)
	{
		std::size_t n = 0;
		for (unsigned char ch : s) {
			if ((ch & 0xC0) != 0x80)
				++n;
			if ((ch & 0xF8) == 0xF0)
				++n;
		}
		return n;
	}
}
