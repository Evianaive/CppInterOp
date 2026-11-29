// Copyright Epic Games, Inc. All Rights Reserved.

#pragma once

template <typename Member>
class TPrivateAccessor {
public:
	inline static typename Member::Type MemberPtr;
};

template <typename Member, typename Member::Type Ptr>
struct TStaticPtrInit {
	struct FConstructPrivateAccessor {
		FConstructPrivateAccessor() {
			TPrivateAccessor<Member>::MemberPtr = Ptr;
		}
	};
	inline static FConstructPrivateAccessor TriggerConstruct;
};

#define DECLARE_PRIVATE_ACCESS(Typename,MemberName,MemberType)\
struct Typename##MemberName##Access{using Type=MemberType Typename::*;};\
template struct TStaticPtrInit<Typename##MemberName##Access,&##Typename##::##MemberName>;\

#define PRIVATE_ACCESS(Typename,MemberName)\
TPrivateAccessor<Typename##MemberName##Access>::MemberPtr


// A way to get a pointer-to-member of private members of a class without explicit friendship.
// It can be used for both data members and member functions.
//
// Use of this macro for any purpose is at the user's own risk and is not supported.
//
// Example:
//
// struct FPrivateStuff
// {
//     explicit FPrivateStuff(int32 InVal)
//     {
//         Val = InVal;
//     }
//
// private:
//     int32 Val;
//
//     void LogVal() const
//     {
//         UE_LOG(LogTemp, Log, TEXT("Val: %d"), Val);
//     }
// };
//
// // These should be defined at global scope
// UE_DEFINE_PRIVATE_MEMBER_PTR(int32, GPrivateStuffValPtr, FPrivateStuff, Val);
// UE_DEFINE_PRIVATE_MEMBER_PTR(void() const, GPrivateStuffLogVal, FPrivateStuff, LogVal);
//
// FPrivateStuff Stuff(5);
//
// (Stuff.*GPrivateStuffLogVal)(); // Logs: "Val: 5"
// Stuff.*GPrivateStuffValPtr = 7;
// (Stuff.*GPrivateStuffLogVal)(); // Logs: "Val: 7"
//
