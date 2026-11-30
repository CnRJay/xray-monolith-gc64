// Copyright (c) 2003 Daniel Wallin and Arvid Norberg

// Permission is hereby granted, free of charge, to any person obtaining a
// copy of this software and associated documentation files (the "Software"),
// to deal in the Software without restriction, including without limitation
// the rights to use, copy, modify, merge, publish, distribute, sublicense,
// and/or sell copies of the Software, and to permit persons to whom the
// Software is furnished to do so, subject to the following conditions:

// The above copyright notice and this permission notice shall be included
// in all copies or substantial portions of the Software.

// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF
// ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED
// TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A
// PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT
// SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR
// ANY CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN
// ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE
// OR OTHER DEALINGS IN THE SOFTWARE.

#pragma once

#include <luabind/config.hpp>

#include <vector>
#include <string>

//#include <luabind/detail/signature_match.hpp>
#include <luabind/detail/overload_rep_base.hpp>
#include <luabind/weak_ref.hpp>

namespace luabind { namespace detail
{
	struct construct_rep
	{
		struct overload_t: public overload_rep_base
		{
			overload_t()
		        : construct_fun(nullptr),
		          wrapped_construct_fun(nullptr),
		          inplace_construct_fun(nullptr),
		          inplace_size(0),
		          inplace_align(1)
			{
			}

			typedef void*(*construct_ptr)(lua_State*, weak_ref const&);
			typedef void*(*wrapped_construct_ptr)(lua_State*, weak_ref const&);
			typedef void*(*inplace_construct_ptr)(lua_State*, void*);
			typedef void(*get_signature_ptr)(lua_State*, string_class&);

			void set_constructor(construct_ptr f) { construct_fun = f; }
			void set_wrapped_constructor(wrapped_construct_ptr f) { wrapped_construct_fun = f; }
			void set_inplace_constructor(inplace_construct_ptr f, size_t sz, size_t align)
			{
				inplace_construct_fun = f;
				inplace_size = sz;
				inplace_align = align;
			}

			void* construct(lua_State* L, weak_ref const& backref) const
			{ 
				return construct_fun(L, backref); 
			}

			void* construct_wrapped(lua_State* L, weak_ref const& ref) const { return wrapped_construct_fun(L, ref); } 
			bool has_wrapped_construct() const { return wrapped_construct_fun != nullptr; }

			void* construct_inplace(lua_State* L, void* storage) const { return inplace_construct_fun(L, storage); }
			bool has_inplace_construct() const { return inplace_construct_fun != nullptr; }
			size_t get_inplace_size() const { return inplace_size; }
			size_t get_inplace_align() const { return inplace_align; }

			void set_arity(const int arity) { m_arity = arity; }

		private:

			construct_ptr construct_fun;
			wrapped_construct_ptr wrapped_construct_fun;
			inplace_construct_ptr inplace_construct_fun;
			size_t inplace_size;
			size_t inplace_align;

		};

		void swap(construct_rep& x)
		{
			std::swap(x.overloads, overloads);
		}

		vector_class<overload_t> overloads;
	};

}}
