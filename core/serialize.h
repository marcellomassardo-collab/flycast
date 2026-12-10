/*
	Copyright 2021 flyinghead

	This file is part of Flycast.

    Flycast is free software: you can redistribute it and/or modify
    it under the terms of the GNU General Public License as published by
    the Free Software Foundation, either version 2 of the License, or
    (at your option) any later version.

    Flycast is distributed in the hope that it will be useful,
    but WITHOUT ANY WARRANTY; without even the implied warranty of
    MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
    GNU General Public License for more details.

    You should have received a copy of the GNU General Public License
    along with Flycast.  If not, see <https://www.gnu.org/licenses/>.
*/
#pragma once
#include "types.h"

#include <cstring>
#include <functional>
#include <limits>

class SerializeBase
{
public:
	class Exception : public std::runtime_error
	{
	public:
		Exception(const char *msg) : std::runtime_error(msg) {}
	};
	
	enum Version : int32_t {
		V42 = 837,
		V43,
		V44,
		V45,
		V46,
		V47,
		V48,
		V49,
		V50,
		V51,
		V52,
		V53,
		V54,
		V55,
		V56,
		V57,
		V58,
		V59,
		V60,
		V61,
		V62,
		Current = V62,

		Next = Current + 1,
	};

	size_t size() const { return _size; }
	bool rollback() const { return _rollback; }

protected:
	SerializeBase(size_t limit, bool rollback)
		: _size(0), limit(limit), _rollback(rollback) {}

	size_t _size;
	size_t limit;
	bool _rollback;
};

class Deserializer : public SerializeBase
{
public:
	// Read data from a stream. Must return the number of bytes actually read.
	using Reader = std::function<size_t(void *, size_t)>;

	Deserializer(const void *data, size_t limit, bool rollback = false);
	Deserializer(Reader reader, size_t limit);

	template<typename T>
	void deserialize(T& obj)
	{
		doDeserialize(&obj, sizeof(T));
	}
	template<typename T>
	void deserialize(T *obj, size_t count)
	{
		doDeserialize(obj, sizeof(T) * count);
	}

	template<typename T>
	void skip(Version minVersion = Next)
	{
		skip(sizeof(T), minVersion);
	}
	void skip(size_t size, Version minVersion = Next)
	{
		if (_version >= minVersion)
			return;
		if (this->_size + size > limit)
		{
			WARN_LOG(SAVESTATE, "Savestate overflow: current %d limit %d sz %d", (int)this->_size, (int)limit, (int)size);
			throw Exception("Invalid savestate");
		}
		if (reader)
		{
			u8 buf[512];
			for (size_t left = size; left > 0; )
			{
				const size_t l = std::min(left, sizeof(buf));
				if (reader(buf, l) != l)
					throw Exception("I/O error");
				left -= l;
			}
		}
		else {
			data += size;
		}
		this->_size += size;
	}

	Version version() const { return _version; }

private:
	void doDeserialize(void *dest, size_t size)
	{
		if (this->_size + size > limit)	// FIXME one more test vs. current
		{
			WARN_LOG(SAVESTATE, "Savestate overflow: current %d limit %d sz %d", (int)this->_size, (int)limit, (int)size);
			throw Exception("Invalid savestate");
		}
		if (reader)
		{
			if (reader(dest, size) != size)
				throw Exception("I/O error");
		}
		else
		{
			memcpy(dest, data, size);
			data += size;
		}
		this->_size += size;
	}

	void readHeader();

	Version _version;
	const u8 *data = nullptr;
	Reader reader;
};

class Serializer : public SerializeBase
{
public:
	Serializer()
		: Serializer(nullptr, std::numeric_limits<size_t>::max(), false) {}

	// Write data to a stream. Must return false if an error occurs.
	using Writer = std::function<bool(const void *, size_t)>;

	Serializer(void *data, size_t limit, bool rollback = false);
	Serializer(Writer writer, size_t limit);

	template<typename T>
	void serialize(const T& obj)
	{
		doSerialize(&obj, sizeof(T));
	}
	template<typename T>
	void serialize(const T *obj, size_t count)
	{
		doSerialize(obj, sizeof(T) * count);
	}

	template<typename T>
	void skip()
	{
		skip(sizeof(T));
	}
	void skip(size_t size)
	{
		if (data != nullptr)
			data += size;
		else if (writer)
		{
			const u8 zeroes[512]{};
			for (size_t left = size; left > 0; )
			{
				const size_t l = std::min(left, sizeof(zeroes));
				if (!writer(zeroes, l))
					throw Exception("I/O error");
				left -= l;
			}
		}
		this->_size += size;
	}
	bool dryrun() const { return data == nullptr && !writer; }

private:
	void doSerialize(const void *src, size_t size)
	{
		if (this->_size + size > limit)
		{
			WARN_LOG(SAVESTATE, "Serializer overflow: current %d limit %d sz %d", (int)this->_size, (int)limit, (int)size);
			throw Exception("Serializer buffer overflow");
		}
		if (data != nullptr)
		{
			memcpy(data, src, size);
			data += size;
		}
		else if (writer && !writer(src, size))
			throw Exception("I/O error");
		this->_size += size;
	}

	void writeHeader();

	u8 *data;
	Writer writer;
};

template<typename T>
Serializer& operator<<(Serializer& ctx, const T& obj) {
	ctx.serialize(obj);
	return ctx;
}

template<typename T>
Deserializer& operator>>(Deserializer& ctx, T& obj) {
	ctx.deserialize(obj);
	return ctx;
}

void dc_serialize(Serializer& ctx);
void dc_deserialize(Deserializer& ctx);
