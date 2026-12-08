
/// The C type of Objective-C booleans: `YES` or `NO`.
typedef signed char BOOL;
/// A signed integer as wide as a pointer.
typedef long NSInteger;
/// An unsigned integer as wide as a pointer.
typedef unsigned long NSUInteger;
/// A floating-point value as wide as a pointer.
typedef double CGFloat;
/// An interval: a start location and a length.
typedef struct _NSRange { NSUInteger location; NSUInteger length; } NSRange;
/// The time in seconds.
typedef double NSTimeInterval;
/// The result of a comparison.
typedef NS_ENUM(NSInteger, NSComparisonResult) { NSOrderedAscending = -1, NSOrderedSame, NSOrderedDescending };
/// Options of a string comparison or search.
typedef NS_OPTIONS(NSUInteger, NSStringCompareOptions) { NSCaseInsensitiveSearch = 1, NSLiteralSearch = 2, NSBackwardsSearch = 4, NSAnchoredSearch = 8, NSNumericSearch = 64 };
/// A string encoding.
typedef NS_ENUM(NSUInteger, NSStringEncoding) { NSASCIIStringEncoding = 1, NSUTF8StringEncoding = 4, NSISOLatin1StringEncoding = 5, NSUTF16StringEncoding = 10 };
/// The value `NSNotFound`: no index was found.
static const NSInteger NSNotFound = 0x7fffffffffffffffL;

/// Logs a message to the console (stderr), with a timestamp and the process name.
/// @param format A format string: printf's directives plus `%@` for an object's description.
void NSLog(NSString *format, ...);
/// A range with the location and length.
NSRange NSMakeRange(NSUInteger location, NSUInteger length);
/// The name of a class.
NSString *NSStringFromClass(Class aClass);
/// The class with a name, or nil.
Class NSClassFromString(NSString *aClassName);
/// The name of a selector.
NSString *NSStringFromSelector(SEL aSelector);
/// The selector with a name.
SEL NSSelectorFromString(NSString *aSelectorName);
/// A range as a string, `{location, length}`.
NSString *NSStringFromRange(NSRange range);
/// The largest location in the range plus one.
NSUInteger NSMaxRange(NSRange range);

/// Writes formatted output to stdout.
int printf(const char *format, ...);
/// Writes formatted output to a stream.
int fprintf(FILE *stream, const char *format, ...);
/// Writes formatted output to a buffer of `size` bytes.
int snprintf(char *str, size_t size, const char *format, ...);
/// Writes a string and a newline to stdout.
int puts(const char *s);
/// Allocates `size` bytes.
void *malloc(size_t size);
/// Allocates `count` zeroed elements of `size` bytes.
void *calloc(size_t count, size_t size);
/// Frees memory malloc allocated.
void free(void *ptr);
/// The length of a C string.
size_t strlen(const char *s);
/// Compares two C strings.
int strcmp(const char *a, const char *b);
/// Ends the process with a status.
void exit(int status);

/// The root protocol: what every object answers.
@protocol NSObject
/// Whether the receiver and an object are equal.
- (BOOL)isEqual:(id)object;
/// A hash code for the receiver.
@property (readonly) NSUInteger hash;
/// The receiver's class.
- (Class)class;
/// The receiver's superclass.
@property (readonly) Class superclass;
/// Whether the receiver is an instance of a class or of a subclass.
- (BOOL)isKindOfClass:(Class)aClass;
/// Whether the receiver is an instance of exactly a class.
- (BOOL)isMemberOfClass:(Class)aClass;
/// Whether the receiver implements or inherits a method.
- (BOOL)respondsToSelector:(SEL)aSelector;
/// Whether the receiver conforms to a protocol.
- (BOOL)conformsToProtocol:(Protocol *)aProtocol;
/// Sends a message to the receiver.
- (id)performSelector:(SEL)aSelector;
/// Sends a message with an argument to the receiver.
- (id)performSelector:(SEL)aSelector withObject:(id)object;
/// A string that describes the receiver (what `%@` prints).
@property (readonly, copy) NSString *description;
/// A string that describes the receiver in the debugger.
@property (readonly, copy) NSString *debugDescription;
@end

/// The root class of most Objective-C class hierarchies.
@interface NSObject <NSObject>
/// A new instance of the receiving class, uninitialized.
+ (instancetype)alloc;
/// A new instance: `[[Class alloc] init]`.
+ (instancetype)new;
/// The class object.
+ (Class)class;
/// The superclass of the receiving class.
+ (Class)superclass;
/// Whether the receiving class is a subclass of a class.
+ (BOOL)isSubclassOfClass:(Class)aClass;
/// Whether instances of the receiving class respond to a selector.
+ (BOOL)instancesRespondToSelector:(SEL)aSelector;
/// A string that describes the receiving class.
+ (NSString *)description;
/// Initializes a newly allocated object.
- (instancetype)init;
/// A copy of the receiver (NSCopying).
- (id)copy;
/// A mutable copy of the receiver (NSMutableCopying).
- (id)mutableCopy;
@end

/// Objects that can be copied.
@protocol NSCopying
- (id)copyWithZone:(NSZone *)zone;
@end

/// Collections that `for (x in collection)` can enumerate.
@protocol NSFastEnumeration
@end

/// An immutable Unicode string.
@interface NSString : NSObject <NSCopying>
/// A string made by a format: printf's directives plus `%@`.
+ (instancetype)stringWithFormat:(NSString *)format, ...;
/// A string copied from a NUL-terminated UTF-8 C string.
+ (instancetype)stringWithUTF8String:(const char *)nullTerminatedCString;
/// A string with the characters of another string.
+ (instancetype)stringWithString:(NSString *)string;
/// The contents of a file, read with an encoding.
+ (instancetype)stringWithContentsOfFile:(NSString *)path encoding:(NSStringEncoding)enc error:(NSError **)error;
/// An empty string.
+ (instancetype)string;
/// Initializes a string made by a format.
- (instancetype)initWithFormat:(NSString *)format, ...;
/// Initializes a string made by a format and a va_list.
- (instancetype)initWithFormat:(NSString *)format arguments:(va_list)argList;
/// Initializes a string from a NUL-terminated UTF-8 C string.
- (instancetype)initWithUTF8String:(const char *)nullTerminatedCString;
/// Initializes a string from bytes in an encoding.
- (instancetype)initWithData:(NSData *)data encoding:(NSStringEncoding)encoding;
/// The number of UTF-16 code units.
@property (readonly) NSUInteger length;
/// A NUL-terminated UTF-8 C string; valid while the string is.
@property (readonly) const char *UTF8String;
/// The string's value as a double.
@property (readonly) double doubleValue;
/// The string's value as an int.
@property (readonly) int intValue;
/// The string's value as an NSInteger.
@property (readonly) NSInteger integerValue;
/// The string's value as a BOOL.
@property (readonly) BOOL boolValue;
/// The string in lower case.
@property (readonly, copy) NSString *lowercaseString;
/// The string in upper case.
@property (readonly, copy) NSString *uppercaseString;
/// The UTF-16 code unit at an index.
- (unichar)characterAtIndex:(NSUInteger)index;
/// A string with another appended.
- (NSString *)stringByAppendingString:(NSString *)aString;
/// A string with a formatted string appended.
- (NSString *)stringByAppendingFormat:(NSString *)format, ...;
/// A string with every occurrence of a target replaced.
- (NSString *)stringByReplacingOccurrencesOfString:(NSString *)target withString:(NSString *)replacement;
/// A string with the characters in a set removed from both ends.
- (NSString *)stringByTrimmingCharactersInSet:(NSCharacterSet *)set;
/// The characters from an index to the end.
- (NSString *)substringFromIndex:(NSUInteger)from;
/// The characters up to an index.
- (NSString *)substringToIndex:(NSUInteger)to;
/// The characters in a range.
- (NSString *)substringWithRange:(NSRange)range;
/// The substrings between occurrences of a separator.
- (NSArray<NSString *> *)componentsSeparatedByString:(NSString *)separator;
/// Whether the string equals another, by their characters.
- (BOOL)isEqualToString:(NSString *)aString;
/// Whether the string starts with a prefix.
- (BOOL)hasPrefix:(NSString *)str;
/// Whether the string ends with a suffix.
- (BOOL)hasSuffix:(NSString *)str;
/// Whether the string contains another.
- (BOOL)containsString:(NSString *)str;
/// The range of the first occurrence of a string; location NSNotFound if none.
- (NSRange)rangeOfString:(NSString *)searchString;
/// Compares with another string.
- (NSComparisonResult)compare:(NSString *)string;
/// The string's bytes in an encoding.
- (NSData *)dataUsingEncoding:(NSStringEncoding)encoding;
/// Writes the string to a file.
- (BOOL)writeToFile:(NSString *)path atomically:(BOOL)useAuxiliaryFile encoding:(NSStringEncoding)enc error:(NSError **)error;
@end

/// A string that can be changed.
@interface NSMutableString : NSString
/// An empty mutable string with room for a number of characters.
+ (instancetype)stringWithCapacity:(NSUInteger)capacity;
/// Appends a string.
- (void)appendString:(NSString *)aString;
/// Appends a formatted string.
- (void)appendFormat:(NSString *)format, ...;
/// Inserts a string at an index.
- (void)insertString:(NSString *)aString atIndex:(NSUInteger)loc;
/// Removes the characters in a range.
- (void)deleteCharactersInRange:(NSRange)range;
/// Replaces the whole contents.
- (void)setString:(NSString *)aString;
@end

/// A set of Unicode characters, for searching and trimming strings.
@interface NSCharacterSet : NSObject
/// Spaces, tabs and newlines.
+ (NSCharacterSet *)whitespaceAndNewlineCharacterSet;
/// Spaces and tabs.
+ (NSCharacterSet *)whitespaceCharacterSet;
/// Decimal digits.
+ (NSCharacterSet *)decimalDigitCharacterSet;
@end

/// An immutable ordered collection of objects (`@[a, b]`).
@interface NSArray<ObjectType> : NSObject <NSCopying, NSFastEnumeration>
/// An empty array.
+ (instancetype)array;
/// An array of one object.
+ (instancetype)arrayWithObject:(ObjectType)anObject;
/// An array of the objects, nil-terminated.
+ (instancetype)arrayWithObjects:(ObjectType)firstObj, ...;
/// An array with the objects of another.
+ (instancetype)arrayWithArray:(NSArray<ObjectType> *)array;
/// The number of objects.
@property (readonly) NSUInteger count;
/// The first object, or nil when empty.
@property (readonly) ObjectType firstObject;
/// The last object, or nil when empty.
@property (readonly) ObjectType lastObject;
/// The object at an index (`array[i]`); raises NSRangeException past the end.
- (ObjectType)objectAtIndex:(NSUInteger)index;
/// The lowest index of an object equal to one; NSNotFound if none.
- (NSUInteger)indexOfObject:(ObjectType)anObject;
/// Whether the array contains an object equal to one.
- (BOOL)containsObject:(ObjectType)anObject;
/// A new array with an object appended.
- (NSArray<ObjectType> *)arrayByAddingObject:(ObjectType)anObject;
/// A new array with the objects of another appended.
- (NSArray<ObjectType> *)arrayByAddingObjectsFromArray:(NSArray<ObjectType> *)otherArray;
/// The objects' descriptions joined by a separator.
- (NSString *)componentsJoinedByString:(NSString *)separator;
/// The objects in a range.
- (NSArray<ObjectType> *)subarrayWithRange:(NSRange)range;
/// The objects sorted by a comparator.
- (NSArray<ObjectType> *)sortedArrayUsingComparator:(NSComparator)cmptr;
/// The objects sorted by a selector each answers.
- (NSArray<ObjectType> *)sortedArrayUsingSelector:(SEL)comparator;
/// Calls a block with each object and its index.
- (void)enumerateObjectsUsingBlock:(void (^)(ObjectType obj, NSUInteger idx, BOOL *stop))block;
@end

/// An ordered collection of objects that can be changed.
@interface NSMutableArray<ObjectType> : NSArray<ObjectType>
/// An empty mutable array with room for a number of objects.
+ (instancetype)arrayWithCapacity:(NSUInteger)numItems;
/// Appends an object.
- (void)addObject:(ObjectType)anObject;
/// Appends the objects of another array.
- (void)addObjectsFromArray:(NSArray<ObjectType> *)otherArray;
/// Inserts an object at an index.
- (void)insertObject:(ObjectType)anObject atIndex:(NSUInteger)index;
/// Removes the object at an index.
- (void)removeObjectAtIndex:(NSUInteger)index;
/// Removes every object equal to one.
- (void)removeObject:(ObjectType)anObject;
/// Removes the last object.
- (void)removeLastObject;
/// Removes every object.
- (void)removeAllObjects;
/// Replaces the object at an index.
- (void)replaceObjectAtIndex:(NSUInteger)index withObject:(ObjectType)anObject;
/// Sorts the array in place by a comparator.
- (void)sortUsingComparator:(NSComparator)cmptr;
@end

/// An immutable collection of key-value pairs (`@{key: value}`).
@interface NSDictionary<KeyType, ObjectType> : NSObject <NSCopying, NSFastEnumeration>
/// An empty dictionary.
+ (instancetype)dictionary;
/// A dictionary of the objects and their keys.
+ (instancetype)dictionaryWithObjects:(NSArray<ObjectType> *)objects forKeys:(NSArray<KeyType> *)keys;
/// The number of entries.
@property (readonly) NSUInteger count;
/// The keys, in no particular order.
@property (readonly, copy) NSArray<KeyType> *allKeys;
/// The values, in no particular order.
@property (readonly, copy) NSArray<ObjectType> *allValues;
/// The value of a key (`dict[key]`), or nil.
- (ObjectType)objectForKey:(KeyType)aKey;
/// Calls a block with each key and value.
- (void)enumerateKeysAndObjectsUsingBlock:(void (^)(KeyType key, ObjectType obj, BOOL *stop))block;
@end

/// A collection of key-value pairs that can be changed.
@interface NSMutableDictionary<KeyType, ObjectType> : NSDictionary<KeyType, ObjectType>
/// An empty mutable dictionary with room for a number of entries.
+ (instancetype)dictionaryWithCapacity:(NSUInteger)numItems;
/// Sets the value of a key (`dict[key] = value`).
- (void)setObject:(ObjectType)anObject forKey:(KeyType)aKey;
/// Removes a key and its value.
- (void)removeObjectForKey:(KeyType)aKey;
/// Removes every entry.
- (void)removeAllObjects;
@end

/// An unordered collection of distinct objects.
@interface NSSet<ObjectType> : NSObject <NSCopying, NSFastEnumeration>
/// A set of the objects of an array.
+ (instancetype)setWithArray:(NSArray<ObjectType> *)array;
/// The number of objects.
@property (readonly) NSUInteger count;
/// The objects, in no particular order.
@property (readonly, copy) NSArray<ObjectType> *allObjects;
/// Whether the set contains an object equal to one.
- (BOOL)containsObject:(ObjectType)anObject;
@end

/// A set that can be changed.
@interface NSMutableSet<ObjectType> : NSSet<ObjectType>
/// Adds an object.
- (void)addObject:(ObjectType)object;
/// Removes an object.
- (void)removeObject:(ObjectType)object;
@end

/// An object holding a C scalar (`@42`, `@3.5`, `@YES`, `@(x)`).
@interface NSNumber : NSObject <NSCopying>
/// A number holding a double.
+ (NSNumber *)numberWithDouble:(double)value;
/// A number holding an int.
+ (NSNumber *)numberWithInt:(int)value;
/// A number holding an NSInteger.
+ (NSNumber *)numberWithInteger:(NSInteger)value;
/// A number holding an unsigned long.
+ (NSNumber *)numberWithUnsignedLong:(unsigned long)value;
/// A number holding a BOOL.
+ (NSNumber *)numberWithBool:(BOOL)value;
/// The value as a double.
@property (readonly) double doubleValue;
/// The value as a float.
@property (readonly) float floatValue;
/// The value as an int.
@property (readonly) int intValue;
/// The value as a long.
@property (readonly) long longValue;
/// The value as an NSInteger.
@property (readonly) NSInteger integerValue;
/// The value as an NSUInteger.
@property (readonly) NSUInteger unsignedIntegerValue;
/// The value as a BOOL.
@property (readonly) BOOL boolValue;
/// The value as a string.
@property (readonly, copy) NSString *stringValue;
/// Compares with another number.
- (NSComparisonResult)compare:(NSNumber *)otherNumber;
@end

/// The singleton that stands for nil in collections.
@interface NSNull : NSObject
/// The singleton.
+ (NSNull *)null;
@end

/// A buffer of bytes.
@interface NSData : NSObject <NSCopying>
/// The contents of a file.
+ (instancetype)dataWithContentsOfFile:(NSString *)path;
/// The number of bytes.
@property (readonly) NSUInteger length;
/// The bytes.
@property (readonly) const void *bytes;
@end

/// Information about an error: a domain, a code and a user-info dictionary.
@interface NSError : NSObject <NSCopying>
/// An error with a domain, a code and user info.
+ (instancetype)errorWithDomain:(NSString *)domain code:(NSInteger)code userInfo:(NSDictionary *)dict;
/// The error domain.
@property (readonly, copy) NSString *domain;
/// The error code.
@property (readonly) NSInteger code;
/// The user info.
@property (readonly, copy) NSDictionary *userInfo;
/// A localized description of the error.
@property (readonly, copy) NSString *localizedDescription;
@end

/// An exception: what `@throw` throws and `@catch` catches.
@interface NSException : NSObject <NSCopying>
/// An exception with a name, a reason and user info.
+ (NSException *)exceptionWithName:(NSString *)name reason:(NSString *)reason userInfo:(NSDictionary *)userInfo;
/// Raises an exception with a name and a formatted reason.
+ (void)raise:(NSString *)name format:(NSString *)format, ...;
/// The exception's name.
@property (readonly, copy) NSString *name;
/// The reason it was raised.
@property (readonly, copy) NSString *reason;
/// The user info.
@property (readonly, copy) NSDictionary *userInfo;
/// Raises the exception.
- (void)raise;
@end

/// A point in time.
@interface NSDate : NSObject <NSCopying>
/// The current date and time.
+ (instancetype)date;
/// The seconds since 1970-01-01 00:00:00 UTC.
@property (readonly) NSTimeInterval timeIntervalSince1970;
/// The seconds since another date.
- (NSTimeInterval)timeIntervalSinceDate:(NSDate *)anotherDate;
@end

/// The process: its arguments, environment and host.
@interface NSProcessInfo : NSObject
/// The process's info.
+ (NSProcessInfo *)processInfo;
/// The command-line arguments.
@property (readonly, copy) NSArray<NSString *> *arguments;
/// The environment variables.
@property (readonly, copy) NSDictionary<NSString *, NSString *> *environment;
@end

/// The file system.
@interface NSFileManager : NSObject
/// The shared file manager.
+ (NSFileManager *)defaultManager;
/// Whether a file or directory exists at a path.
- (BOOL)fileExistsAtPath:(NSString *)path;
/// The names in a directory.
- (NSArray<NSString *> *)contentsOfDirectoryAtPath:(NSString *)path error:(NSError **)error;
@end

/// A pool that releases the autoreleased objects when it is drained (`@autoreleasepool { }`).
@interface NSAutoreleasePool : NSObject
- (void)drain;
@end
